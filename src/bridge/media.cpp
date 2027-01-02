#include "bridge/media.hpp"

#include "audio/dsp.hpp"
#include "mxl/domain.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>

namespace ttb
{
namespace
{
constexpr int kBlock = 480; // 10 ms at 48 kHz
Rate const kAudioRate{48000, 1};

std::int64_t nowMs()
{
    return monoNowMs();
}

std::int64_t samplesToNs(std::int64_t samples)
{
    return samples * 62'500 / 3; // 48 kHz
}

// What comes out of an Opus decoder is this much later than the RTP time of its packet says: the look-ahead of
// libopus (312 samples at 48 kHz, RFC 7845 4.2), which every browser and this bridge use to encode.
constexpr std::int64_t kOpusDelay = 312;

// Lip sync: tells the video side where this audio is on the MXL time line, and the jitter buffer where it
// should be. `start`: the sample index of the block that is played next.
void syncAudio(AvSync& sync, ConsumerMedia& consumer, std::int64_t start)
{
    auto& jitter = consumer.jitter;
    if (!jitter.stats().active)
    {
        return;
    }
    auto const plays = samplesToNs(start - jitter.playPosition() + kOpusDelay);
    auto const need = plays - samplesToNs(std::llround(std::max(0.0, jitter.extraDepth())));
    if (auto const wanted = sync.audio(static_cast<std::int64_t>(taiNowNs()), need, plays, consumer.clock.offset()))
    {
        jitter.syncTo(start + kOpusDelay - (*wanted * 3 + 31'250) / 62'500);
    }
}
} // namespace

struct MediaEngine::Channel
{
    ChannelFlows flows;
    ChannelStats stats;
    std::unique_ptr<MxlAudioWriter> writer; // null while the return is off
    bool switching = false;                 // a WriterJob of this channel is under way
    bool returnMissing = true;              // the return is on and could not be made (yet)
    bool started = false;                   // the first WriterJob was given
    std::int64_t retryMs = 0;
    MxlAudioReader reader;
    std::string openedDomain;
    std::string openedFlow;
    std::string openedPath;
    std::int64_t lastSearchMs = 0; // last signal or last look for a live flow in another domain
    bool searching = false;        // a Search of this channel is under way
    std::vector<float> input; // this tick's talk input, stereo, kBlock frames
    bool inputValid = false;
    std::vector<float> output; // this tick's return, stereo
    std::vector<float> raw;
};

MediaPort::MediaPort(std::string id, int frameMs, int bitrate) : id_(std::move(id)), encoder_(frameMs, bitrate)
{
    sendSocket_.bind(0);
}

void MediaPort::setControl(PortControl const& control)
{
    std::lock_guard const lock(mu_);
    control_ = control;
}

PortControl MediaPort::control() const
{
    std::lock_guard const lock(mu_);
    return control_;
}

void MediaPort::addConsumer(std::unique_ptr<ConsumerMedia> consumer)
{
    std::lock_guard const lock(mu_);
    adds_.push_back(std::move(consumer));
}

void MediaPort::removeConsumer(std::string const& consumerId)
{
    std::lock_guard const lock(mu_);
    removes_.push_back(consumerId);
}

void MediaPort::removeAllConsumers()
{
    std::lock_guard const lock(mu_);
    adds_.clear();
    removeAll_ = true;
}

void MediaPort::setConsumerGain(std::string const& producerId, float gain)
{
    std::lock_guard const lock(mu_);
    gains_[producerId] = gain;
}

void MediaPort::setSync(std::shared_ptr<AvSync> sync, std::string const& producerId)
{
    std::lock_guard const lock(mu_);
    sync_ = std::move(sync);
    syncProducer_ = producerId;
}

std::vector<ConsumerSnapshot> MediaPort::consumers() const
{
    std::lock_guard const lock(mu_);
    return snapshot_;
}

MediaEngine::MediaEngine(EnvConfig const& env, MxlDomain* output, bool excludeOwnPorts) : env_(env), output_(output), excludeOwn_(excludeOwnPorts)
{
}

MediaEngine::~MediaEngine()
{
    stop();
}

void MediaEngine::start()
{
    running_.store(true);
    searchThread_ = std::thread([this] { searchLoop(); });
    writerThread_ = std::thread([this] { writerLoop(); });
    thread_ = std::thread([this] { run(); });
}

void MediaEngine::stop()
{
    running_.store(false);
    beat_.end();
    if (thread_.joinable())
    {
        thread_.join();
    }
    {
        std::lock_guard const lock(helperMu_);
    }
    helperCv_.notify_all();
    for (auto* helper : {&writerThread_, &searchThread_})
    {
        if (helper->joinable())
        {
            helper->join();
        }
    }
    beat_.end();
    // Release the readers and writers (SPECIFICATION.md §11.4, first shutdown step).
    // The channels themselves stay: the API may still read their counters.
    writerJobs_.clear();
    writersDone_.clear();
    for (auto& c : channels_)
    {
        c->writer.reset();
        c->reader.close();
    }
    inputDomains_.clear();
}

std::shared_ptr<MediaPort> MediaEngine::addPort(std::string const& id)
{
    auto port = std::make_shared<MediaPort>(id, env_.opusFrameMs, env_.opusBitrate);
    std::lock_guard const lock(mu_);
    ports_[id] = port;
    return port;
}

void MediaEngine::removePort(std::string const& id, std::shared_ptr<MediaPort> const& port)
{
    std::lock_guard const lock(mu_);
    auto const it = ports_.find(id);
    if (it != ports_.end() && it->second == port)
    {
        ports_.erase(it);
    }
}

void MediaEngine::setChannels(std::vector<ChannelFlows> const& channels)
{
    std::lock_guard const lock(mu_);
    pendingChannels_ = channels;
    channelsChanged_ = true;
}

void MediaEngine::setExcludeOwnPorts(bool exclude)
{
    excludeOwn_.store(exclude);
}

ChannelStats const* MediaEngine::channelStats(int number) const
{
    std::lock_guard const lock(mu_);
    for (auto const& c : channels_)
    {
        if (c->flows.number == number)
        {
            return &c->stats;
        }
    }
    return nullptr;
}

// Opens (or re-opens) each channel's IS-05 input flow; at most every 200 ms.
void MediaEngine::openInputs()
{
    auto const now = nowMs();
    std::vector<Search> found;
    std::vector<Search> searches;
    {
        std::lock_guard const lock(helperMu_);
        found.swap(found_);
    }
    bool const due = now - lastOpenMs_ >= 200;
    if (!due && found.empty())
    {
        return;
    }
    if (due)
    {
        lastOpenMs_ = now;
    }
    for (auto& c : channels_)
    {
        std::string path; // where the look-up found the flow
        for (auto const& search : found)
        {
            if (search.channel == c->flows.number)
            {
                c->searching = false;
                if (search.domainId == c->flows.audioDomainId && search.flowId == c->flows.audioFlowId)
                {
                    path = search.path;
                }
            }
        }
        auto const startSearch = [&](std::string const& current) {
            if (due && !c->searching)
            {
                c->searching = true;
                c->lastSearchMs = now;
                searches.push_back({c->flows.number, c->flows.audioDomainId, c->flows.audioFlowId, current, {}});
            }
        };
        bool const wanted = !c->flows.audioFlowId.empty();
        bool const same = c->openedDomain == c->flows.audioDomainId && c->openedFlow == c->flows.audioFlowId;
        bool moved = false;
        if (c->inputValid)
        {
            c->lastSearchMs = now;
        }
        else if (wanted && same && c->reader.isOpen() && now - c->lastSearchMs >= 1000)
        {
            // No signal: the live flow can be in another domain with the same id now.
            startSearch(c->openedPath);
        }
        if (!c->inputValid && !path.empty())
        {
            moved = path != c->openedPath;
        }
        if (c->reader.isOpen() && (!wanted || !same || moved || c->reader.replaced()))
        {
            c->reader.close();
            c->openedDomain.clear();
            c->openedFlow.clear();
        }
        if (!wanted || c->reader.isOpen())
        {
            c->stats.inputOpen.store(c->reader.isOpen());
            continue;
        }
        if (path.empty())
        {
            startSearch({});
        }
        else
        {
            auto& domain = inputDomains_[path];
            if (!domain)
            {
                try
                {
                    domain = std::make_unique<MxlDomain>(path, std::string(), env_.mxlHistoryNs, false);
                }
                catch (std::exception const& ex)
                {
                    log::warn("mxl_domain_open_failed", {{"path", path}, {"error", ex.what()}});
                }
            }
            if (domain && c->reader.open(*domain, c->flows.audioFlowId))
            {
                c->openedDomain = c->flows.audioDomainId;
                c->openedFlow = c->flows.audioFlowId;
                c->openedPath = path;
                c->lastSearchMs = now;
                log::info("talk_input_open", {{"channel", std::to_string(c->flows.number)}, {"flow", c->flows.audioFlowId}, {"channels", std::to_string(c->reader.channels())}});
            }
        }
        c->stats.inputOpen.store(c->reader.isOpen());
    }
    if (!searches.empty())
    {
        {
            std::lock_guard const lock(helperMu_);
            searches_.insert(searches_.end(), searches.begin(), searches.end());
        }
        helperCv_.notify_all();
    }
}

// Opens and releases the writers of the return flows, as the channels' IS-05 state asks for.
void MediaEngine::switchWriters()
{
    auto const now = nowMs();
    std::vector<WriterJob> done;
    std::vector<WriterJob> jobs;
    {
        std::lock_guard const lock(helperMu_);
        done.swap(writersDone_);
    }
    bool ready = !channels_.empty();
    for (auto& c : channels_)
    {
        for (auto& job : done)
        {
            if (job.channel == c->flows.number)
            {
                c->switching = false;
                c->writer = std::move(job.writer);
                c->returnMissing = job.open && !c->writer;
                c->retryMs = c->returnMissing ? now + 5000 : 0;
            }
        }
        if (!c->flows.returnOn)
        {
            c->returnMissing = false;
            c->retryMs = 0;
        }
        // A sender that is off at the start gets a job too: a killed run can have left its flow.
        if (!c->switching && (!c->started || c->flows.returnOn != (c->writer != nullptr)) && now >= c->retryMs)
        {
            c->switching = true;
            c->started = true;
            jobs.push_back({c->flows.number, c->flows.returnOn, c->flows.returnFlowId, c->flows.label, std::move(c->writer)});
        }
        ready = ready && !c->returnMissing;
    }
    flowsReady_.store(ready);
    if (!jobs.empty())
    {
        {
            std::lock_guard const lock(helperMu_);
            std::move(jobs.begin(), jobs.end(), std::back_inserter(writerJobs_));
        }
        helperCv_.notify_all();
    }
}

void MediaEngine::doWriterJob(WriterJob& job)
{
    job.writer.reset();
    if (!job.open)
    {
        if (removeDeadFlow(output_->path(), job.flowId))
        {
            log::info("return_flow_left_removed", {{"channel", std::to_string(job.channel)}, {"flow", job.flowId}});
        }
        return;
    }
    try
    {
        job.writer = std::make_unique<MxlAudioWriter>(*output_, job.flowId, job.label + " TalkToMe return", job.label + ":Return", 2);
    }
    catch (std::exception const& ex)
    {
        log::error("return_flow_failed", {{"channel", std::to_string(job.channel)}, {"error", ex.what()}});
    }
}

void MediaEngine::writerLoop()
{
    std::unique_lock lock(helperMu_);
    while (running_.load())
    {
        if (writerJobs_.empty())
        {
            helperCv_.wait(lock);
            continue;
        }
        auto job = std::move(writerJobs_.front());
        writerJobs_.erase(writerJobs_.begin());
        lock.unlock();
        doWriterJob(job);
        lock.lock();
        writersDone_.push_back(std::move(job));
    }
}

void MediaEngine::searchLoop()
{
    std::unique_lock lock(helperMu_);
    while (running_.load())
    {
        if (searches_.empty())
        {
            helperCv_.wait(lock);
            continue;
        }
        auto search = std::move(searches_.front());
        searches_.erase(searches_.begin());
        lock.unlock();
        search.path = findFlowDomain(env_.mxlDomainScanPath, search.domainId, search.flowId, search.current);
        lock.lock();
        found_.push_back(std::move(search));
    }
}

void MediaEngine::run()
{
    auto const blockNs = 10'000'000ULL;
    std::uint64_t next = (taiNowNs() / blockNs + 1) * blockNs;
    while (running_.load())
    {
        beat_.beat();
        auto const now = taiNowNs();
        if (now < next)
        {
            std::this_thread::sleep_for(std::chrono::nanoseconds(next - now));
            continue;
        }
        if (now - next > 4 * blockNs)
        {
            // Fell more than 4 blocks behind (a stall): continue at the current block.
            lateTicks_.fetch_add(1);
            next = (now / blockNs) * blockNs;
        }
        tick(grainIndexAt(kAudioRate, next));
        ticks_.fetch_add(1);
        next += blockNs;
    }
    beat_.end();
}

void MediaEngine::tick(std::uint64_t endIndex)
{
    std::vector<std::shared_ptr<MediaPort>> ports;
    {
        std::lock_guard const lock(mu_);
        if (channelsChanged_)
        {
            channelsChanged_ = false;
            for (auto const& flows : pendingChannels_)
            {
                auto it = std::find_if(channels_.begin(), channels_.end(), [&](auto const& c) { return c->flows.number == flows.number; });
                if (it == channels_.end())
                {
                    auto c = std::make_unique<Channel>();
                    c->flows = flows;
                    channels_.push_back(std::move(c));
                }
                else
                {
                    (*it)->flows = flows;
                }
            }
        }
        for (auto const& [id, port] : ports_)
        {
            ports.push_back(port);
        }
    }
    switchWriters();
    openInputs();

    // 1. Talk inputs from MXL, TALK_READ_OFFSET_MS behind now.
    std::uint64_t const readEnd = endIndex - static_cast<std::uint64_t>(env_.talkReadOffsetMs) * 48;
    for (auto& c : channels_)
    {
        c->input.assign(kBlock * 2, 0.0F);
        c->output.assign(kBlock * 2, 0.0F);
        c->inputValid = false;
        if (!c->reader.isOpen())
        {
            continue;
        }
        if (!c->reader.read(readEnd, kBlock, 0, c->raw))
        {
            c->stats.lateIn.fetch_add(1);
            continue;
        }
        int const width = c->reader.channels();
        auto const& picks = c->flows.audioChannels;
        int const left = std::clamp(picks.empty() ? 1 : picks[0], 1, width) - 1;
        int const right = std::clamp(picks.size() > 1 ? picks[1] : (picks.empty() ? 1 : picks[0]), 1, width) - 1;
        for (int i = 0; i < kBlock; ++i)
        {
            c->input[static_cast<std::size_t>(2 * i)] = c->raw[static_cast<std::size_t>(i * width + left)];
            c->input[static_cast<std::size_t>(2 * i + 1)] = c->raw[static_cast<std::size_t>(i * width + right)];
        }
        c->inputValid = true;
    }
    auto channelOf = [&](int number) -> Channel* {
        for (auto& c : channels_)
        {
            if (c->flows.number == number)
            {
                return c.get();
            }
        }
        return nullptr;
    };

    std::int64_t const arrival = static_cast<std::int64_t>(endIndex);
    std::vector<float> talk(kBlock * 2);
    std::vector<float> mix(kBlock * 2);
    std::uint8_t packet[2048];
    bool const excludeOwn = excludeOwn_.load();
    for (auto const& port : ports)
    {
        PortControl control;
        std::shared_ptr<AvSync> sync;
        std::string syncProducer;
        {
            std::lock_guard const lock(port->mu_);
            control = port->control_;
            sync = port->sync_;
            syncProducer = port->syncProducer_;
            if (port->removeAll_)
            {
                port->live_.clear();
                port->removeAll_ = false;
            }
            for (auto const& id : port->removes_)
            {
                port->live_.erase(id);
            }
            port->removes_.clear();
            for (auto& add : port->adds_)
            {
                auto const id = add->consumerId;
                port->live_[id] = std::move(add);
            }
            port->adds_.clear();
            for (auto& [id, consumer] : port->live_)
            {
                auto const g = port->gains_.find(consumer->producerId);
                consumer->gain = g == port->gains_.end() ? 1.0F : g->second;
            }
        }

        // 2. Talk path: input (or tone) × gain, or silence while closed; Opus; RTP at the TAI pace.
        Channel* in = channelOf(control.inChannel);
        std::fill(talk.begin(), talk.end(), 0.0F);
        bool const haveInput = in != nullptr && in->inputValid;
        port->stats.inputMissing.store(!haveInput && control.toneHz == 0);
        if (control.toneHz > 0)
        {
            port->tone_.fill(control.toneHz, talk.data(), kBlock);
        }
        else if (haveInput)
        {
            for (int i = 0; i < kBlock; ++i)
            {
                talk[static_cast<std::size_t>(2 * i)] = in->input[static_cast<std::size_t>(2 * i + (control.inLeft == 2 ? 1 : 0))];
                talk[static_cast<std::size_t>(2 * i + 1)] = in->input[static_cast<std::size_t>(2 * i + (control.inRight == 1 ? 0 : 1))];
            }
        }
        float const inGain = control.inMuted ? 0.0F : dbToGain(control.inGainDb);
        for (auto& v : talk)
        {
            v *= inGain;
        }
        auto const level = measure(talk.data(), talk.size());
        port->stats.inputDb.store(level.rmsDb);
        port->stats.inputPeakDb.store(level.peakDb);
        if (!control.open)
        {
            std::fill(talk.begin(), talk.end(), 0.0F);
        }
        if (control.sendReady && control.inChannel > 0)
        {
            if (port->fifo_.empty())
            {
                // The audio's own MXL position (read TALK_READ_OFFSET_MS behind now).
                port->fifoEnd_ = readEnd;
            }
            else
            {
                port->fifoEnd_ += kBlock;
            }
            port->fifo_.insert(port->fifo_.end(), talk.begin(), talk.end());
            int const frame = port->encoder_.frameSamples();
            while (static_cast<int>(port->fifo_.size()) >= frame * 2)
            {
                // RTP time = the MXL sample index of the frame's first sample (both 48 kHz, §5).
                std::uint64_t const firstIndex = port->fifoEnd_ - port->fifo_.size() / 2;
                auto const payload = port->encoder_.encode(port->fifo_.data());
                port->fifo_.erase(port->fifo_.begin(), port->fifo_.begin() + frame * 2);
                if (payload.empty())
                {
                    port->stats.encoderErrors.fetch_add(1);
                    continue;
                }
                RtpHeader h;
                h.payloadType = control.send.payloadType;
                h.sequence = port->sequence_++;
                h.timestamp = static_cast<std::uint32_t>(firstIndex);
                h.ssrc = control.send.ssrc;
                auto const rtp = buildRtp(h, payload.data(), payload.size());
                if (port->sendSocket_.sendTo(control.send.ip, control.send.port, rtp.data(), rtp.size()))
                {
                    port->stats.rtpSent.fetch_add(1);
                }
            }
        }
        else
        {
            port->fifo_.clear();
        }

        // 3. Receive path: drain the sockets, keep the NAT entries open, mix every source.
        std::fill(mix.begin(), mix.end(), 0.0F);
        auto const ms = nowMs();
        for (auto& [id, consumer] : port->live_)
        {
            while (true)
            {
                auto const n = consumer->socket.receive(packet, sizeof(packet));
                if (n <= 0)
                {
                    break;
                }
                std::uint8_t const* payload = nullptr;
                std::size_t size = 0;
                auto const header = parseRtp(packet, static_cast<std::size_t>(n), &payload, &size);
                if (header && size > 0)
                {
                    consumer->jitter.push(header->sequence, header->timestamp, payload, size, arrival);
                    port->stats.rtpReceived.fetch_add(1);
                }
                else if (!header && consumer->ssrc != 0 && consumer->jitter.stats().packets > 0)
                {
                    if (auto const report = parseSenderReport(packet, static_cast<std::size_t>(n), consumer->ssrc))
                    {
                        consumer->clock.add(report->ntpNs, samplesToNs(consumer->jitter.position(report->rtp)));
                    }
                }
            }
            if (ms - consumer->lastKeepaliveMs >= 1000)
            {
                // RTCP every second holds the NAT and conntrack entries (§6, conntrack 30 s).
                auto const rr = buildRtcpReceiverReport(consumer->localSsrc);
                consumer->socket.sendTo(consumer->serverIp, consumer->serverPort, rr.data(), rr.size());
                consumer->lastKeepaliveMs = ms;
            }
            if (consumer->ownBridgePort && excludeOwn)
            {
                // Still drained above so its buffer does not grow; just not mixed.
                std::vector<float> discard(kBlock * 2, 0.0F);
                consumer->jitter.pull(kBlock, 0.0F, discard.data());
                continue;
            }
            if (sync && consumer->producerId == syncProducer)
            {
                syncAudio(*sync, *consumer, static_cast<std::int64_t>(endIndex) - kBlock);
            }
            consumer->jitter.pull(kBlock, consumer->gain, mix.data());
        }
        float const outGain = control.outMuted ? 0.0F : dbToGain(control.outGainDb);
        std::vector<float> out(kBlock * 2);
        for (int i = 0; i < kBlock; ++i)
        {
            float const l = softClip(mix[static_cast<std::size_t>(2 * i)] * outGain);
            float const r = softClip(mix[static_cast<std::size_t>(2 * i + 1)] * outGain);
            out[static_cast<std::size_t>(2 * i)] = control.outLeft == 2 ? r : l;
            out[static_cast<std::size_t>(2 * i + 1)] = control.outRight == 1 ? l : r;
        }
        auto const outLevel = measure(out.data(), out.size());
        port->stats.outputDb.store(outLevel.rmsDb);
        port->stats.outputPeakDb.store(outLevel.peakDb);
        if (Channel* outChannel = channelOf(control.outChannel))
        {
            for (std::size_t i = 0; i < out.size(); ++i)
            {
                outChannel->output[i] += out[i];
            }
        }
        {
            std::vector<ConsumerSnapshot> snap;
            for (auto const& [id, consumer] : port->live_)
            {
                snap.push_back({consumer->consumerId, consumer->speakerName, consumer->speakerUserId, consumer->via, consumer->ownBridgePort, consumer->localPort, consumer->gain,
                    consumer->jitter.stats()});
            }
            std::lock_guard const lock(port->mu_);
            port->snapshot_ = std::move(snap);
        }
    }

    // 4. Return flows: silence when nobody talks (F4). One that is switched off has no writer.
    for (auto& c : channels_)
    {
        for (auto& v : c->output)
        {
            v = softClip(v);
        }
        c->stats.returnDb.store(measure(c->output.data(), c->output.size()).rmsDb);
        if (c->writer)
        {
            if (c->writer->write(endIndex, c->output.data(), kBlock, 2))
            {
                c->stats.blocksOut.fetch_add(1);
            }
            else
            {
                c->stats.lateOut.fetch_add(1);
            }
        }
    }
}
} // namespace ttb
