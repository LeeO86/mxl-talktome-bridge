#pragma once

#include "audio/dsp.hpp"
#include "audio/jitter.hpp"
#include "audio/opus.hpp"
#include "config/config.hpp"
#include "media/avsync.hpp"
#include "rtp/rtp.hpp"
#include "ttm/api.hpp"
#include "util/heartbeat.hpp"

#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ttb
{
class MxlDomain;
class MxlAudioWriter;

// One consumed producer: its local UDP port, its jitter buffer, and where the server sends from.
struct ConsumerMedia
{
    ConsumerMedia() = default;
    ConsumerMedia(ConsumerMedia const&) = delete;
    ConsumerMedia& operator=(ConsumerMedia const&) = delete;
    // Gives the local port back to the pool.
    ~ConsumerMedia()
    {
        socket.close();
        if (pool != nullptr && localPort > 0)
        {
            pool->release(localPort);
        }
    }
    PortPool* pool = nullptr;
    std::string consumerId;
    std::string producerId;
    int speakerUserId = 0;
    std::string speakerName;
    // The target the talker reaches this port through ("conference 3", "user 12"): its volume applies.
    std::string via;
    // The producer belongs to another port of this bridge (F6 option).
    bool ownBridgePort = false;
    float gain = 1.0F;
    UdpSocket socket;
    int localPort = 0;
    std::string serverIp;
    int serverPort = 0;
    std::uint32_t localSsrc = 0;
    std::uint32_t ssrc = 0; // of the media, as TalkToMe names it (0 = not named)
    std::int64_t lastKeepaliveMs = 0;
    JitterBuffer jitter;
    SenderClock clock; // from the RTCP sender reports, for the lip sync
};

// What the port's control thread tells the media engine (copied once per tick).
struct PortControl
{
    bool feed = false;
    int inChannel = 0;  // 1-based virtual channel of the input device, 0 = none
    int inLeft = 1;     // which side of the channel's stereo pair goes left/right (1 or 2)
    int inRight = 2;
    int outChannel = 0; // 1-based virtual channel of the output device, 0 = none
    int outLeft = 1;
    int outRight = 2;
    bool sendReady = false;
    SendTransport send;
    // The talk path carries the input (true) or silence (false). Feeds are always open.
    bool open = false;
    double inGainDb = 0;
    bool inMuted = false;
    double outGainDb = 0;
    bool outMuted = false;
    int toneHz = 0;
};

// Counters and levels of one port, written by the engine, read by the API and the port thread.
struct PortMediaStats
{
    std::atomic<double> inputDb{-120};
    std::atomic<double> inputPeakDb{-120};
    std::atomic<double> outputDb{-120};
    std::atomic<double> outputPeakDb{-120};
    std::atomic<bool> inputMissing{true};
    std::atomic<std::uint64_t> rtpSent{0};
    std::atomic<std::uint64_t> rtpReceived{0};
    std::atomic<std::uint64_t> encoderErrors{0};
};

struct ConsumerSnapshot
{
    std::string consumerId;
    std::string speakerName;
    int speakerUserId = 0;
    std::string via;
    bool own = false;
    int localPort = 0;
    float gain = 1.0F;
    JitterStats jitter;
};

// The media side of one TalkToMe port. The control thread sets `control` and adds or removes
// consumers; the engine thread does all audio work.
class MediaPort
{
public:
    explicit MediaPort(std::string id, int frameMs, int bitrate);

    void setControl(PortControl const& control);
    [[nodiscard]] PortControl control() const;
    void addConsumer(std::unique_ptr<ConsumerMedia> consumer);
    void removeConsumer(std::string const& consumerId);
    void removeAllConsumers();
    void setConsumerGain(std::string const& producerId, float gain);
    // Lip sync (F13): the audio of this producer waits for the video of its feed. Null: no audio does.
    void setSync(std::shared_ptr<AvSync> sync, std::string const& producerId);
    [[nodiscard]] std::vector<ConsumerSnapshot> consumers() const;
    [[nodiscard]] std::string const& id() const { return id_; }
    PortMediaStats stats;

private:
    friend class MediaEngine;
    std::string id_;
    mutable std::mutex mu_;
    PortControl control_;
    std::vector<std::unique_ptr<ConsumerMedia>> adds_;
    std::vector<std::string> removes_;
    bool removeAll_ = false;
    std::map<std::string, float> gains_;
    std::shared_ptr<AvSync> sync_;
    std::string syncProducer_;
    std::vector<ConsumerSnapshot> snapshot_;

    // Engine thread only.
    OpusEncoder encoder_;
    UdpSocket sendSocket_;
    std::uint16_t sequence_ = 0;
    std::vector<float> fifo_;      // talk audio waiting for a full Opus frame
    std::uint64_t fifoEnd_ = 0;    // MXL sample index just after the last sample in fifo_
    std::map<std::string, std::unique_ptr<ConsumerMedia>> live_;
    ToneGenerator tone_;
};

struct ChannelStats
{
    std::atomic<std::uint64_t> lateIn{0};    // talk input blocks not available in time
    std::atomic<std::uint64_t> lateOut{0};   // return blocks not written
    std::atomic<std::uint64_t> blocksOut{0};
    std::atomic<bool> inputOpen{false};
    std::atomic<double> returnDb{-120};
};

// The 10 ms TAI tick (SPECIFICATION.md §5): reads every channel's talk input from MXL, encodes and
// sends each port's talk path, receives and mixes each port's consumers, and writes every
// channel's return flow (silence when nobody talks), except those switched off by IS-05.
class MediaEngine
{
public:
    struct ChannelFlows
    {
        int number = 0;
        std::string label;
        std::string returnFlowId;
        bool returnOn = true; // false: switched off by IS-05, the flow is not written
        std::vector<int> audioChannels{1, 2};
        std::string audioDomainId;
        std::string audioFlowId;
    };

    MediaEngine(EnvConfig const& env, MxlDomain* output, bool excludeOwnPorts);
    ~MediaEngine();

    void start();
    void stop();
    std::shared_ptr<MediaPort> addPort(std::string const& id);
    // Removes the port only while `port` is still the one registered under `id`: a port that is
    // replaced (new input device) is destroyed after its successor registered under the same id.
    void removePort(std::string const& id, std::shared_ptr<MediaPort> const& port);
    void setChannels(std::vector<ChannelFlows> const& channels);
    void setExcludeOwnPorts(bool exclude);
    [[nodiscard]] ChannelStats const* channelStats(int number) const;
    // True when the return flow of every channel that is switched on exists (part of /readyz).
    [[nodiscard]] bool flowsReady() const { return flowsReady_.load(); }
    [[nodiscard]] std::uint64_t ticks() const { return ticks_.load(); }
    [[nodiscard]] std::uint64_t lateTicks() const { return lateTicks_.load(); }

private:
    struct Channel;
    // A look-up of the domain that holds a flow (findFlowDomain). It reads files and can take
    // milliseconds, so searchLoop() does it, not the 10 ms tick.
    struct Search
    {
        int channel = 0;
        std::string domainId;
        std::string flowId;
        std::string current; // the domain folder that is open ("" = none)
        std::string path;    // the result
    };
    // Opening a return flow's writer, or releasing it, which removes the flow from the disk. Also
    // file work, so that the other return flows do not wait for it. It has its own thread
    // (writerLoop()): a look-up that hangs in a foreign domain must not hold up a sender.
    struct WriterJob
    {
        int channel = 0;
        bool open = false;
        std::string flowId;
        std::string label;
        std::unique_ptr<MxlAudioWriter> writer; // to release, or the result
    };
    void run();
    void searchLoop();
    void writerLoop();
    void doWriterJob(WriterJob& job);
    void tick(std::uint64_t endIndex);
    void switchWriters();
    void openInputs();

    EnvConfig env_;
    MxlDomain* output_;
    std::atomic<bool> excludeOwn_;
    std::atomic<bool> running_{false};
    std::thread thread_;
    mutable std::mutex mu_;
    std::map<std::string, std::shared_ptr<MediaPort>> ports_;
    std::vector<ChannelFlows> pendingChannels_;
    bool channelsChanged_ = false;
    std::vector<std::unique_ptr<Channel>> channels_;
    std::map<std::string, std::unique_ptr<MxlDomain>> inputDomains_;
    std::atomic<bool> flowsReady_{false};
    std::atomic<std::uint64_t> ticks_{0};
    std::atomic<std::uint64_t> lateTicks_{0};
    std::int64_t lastOpenMs_ = 0;
    Heartbeat beat_{"audio"};
    std::thread searchThread_;
    std::thread writerThread_;
    std::mutex helperMu_;
    std::condition_variable helperCv_;
    std::vector<Search> searches_; // to do
    std::vector<Search> found_;    // done, for the next tick
    std::vector<WriterJob> writerJobs_;  // to do
    std::vector<WriterJob> writersDone_; // done, for the next tick
};
} // namespace ttb
