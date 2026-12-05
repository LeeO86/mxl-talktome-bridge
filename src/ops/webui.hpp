#pragma once

// The web page on WEB_PORT: status, ports, channels, tally and settings. One file, no build step;
// it only calls this process's own API (README "API").
namespace ttb
{
inline constexpr char const* kWebUi = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>mxl-talktome-bridge</title>
<style>
:root{--bg:#f6f7f9;--card:#fff;--text:#1d2329;--muted:#5d6873;--line:#dde2e7;--ok:#1f8a4c;--warn:#b26a00;--bad:#c0392b;--accent:#2563eb}
@media (prefers-color-scheme:dark){:root{--bg:#14181c;--card:#1d2328;--text:#e6e9ec;--muted:#9aa5ae;--line:#2e363d;--ok:#3fbf75;--warn:#e0a030;--bad:#e5655a;--accent:#6c9cff}}
*{box-sizing:border-box}body{margin:0;font:14px/1.45 system-ui,sans-serif;background:var(--bg);color:var(--text)}
header{padding:14px 16px;border-bottom:1px solid var(--line);display:flex;gap:12px;align-items:center;flex-wrap:wrap}
h1{font-size:17px;margin:0}h2{font-size:15px;margin:0 0 8px}main{padding:16px;display:grid;gap:16px;max-width:1200px}
.card{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:14px;overflow-x:auto}
table{border-collapse:collapse;width:100%}th,td{text-align:left;padding:6px 8px;border-bottom:1px solid var(--line);vertical-align:top}th{color:var(--muted);font-weight:600}
.pill{display:inline-block;padding:1px 8px;border-radius:10px;font-size:12px;border:1px solid var(--line)}
.ok{color:var(--ok)}.warn{color:var(--warn)}.bad{color:var(--bad)}.muted{color:var(--muted)}
button{font:inherit;padding:4px 10px;border-radius:6px;border:1px solid var(--line);background:var(--card);color:var(--text);cursor:pointer}
button.on{background:var(--accent);color:#fff;border-color:var(--accent)}
input,select,textarea{font:inherit;padding:4px 6px;border:1px solid var(--line);border-radius:6px;background:var(--bg);color:var(--text)}
textarea{width:100%;min-height:90px;font-family:ui-monospace,monospace}.row{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin:6px 0}
</style></head><body>
<header><h1>mxl-talktome-bridge</h1><span id="summary" class="muted">loading…</span></header>
<main>
<section class="card"><h2>Bridge</h2><div id="bridge"></div></section>
<section class="card"><h2>TalkToMe ports</h2><div id="ports" class="muted">No ports assigned. Assign users or feeds to this bridge in TalkToMe's admin.</div></section>
<section class="card"><h2>Channels</h2><div id="channels"></div></section>
<section class="card"><h2>Tally</h2><div id="tally"></div></section>
<section class="card"><h2>Settings</h2>
<div class="row"><label><input type="checkbox" id="excludeOwn"> Exclude this bridge's other ports from each return (mix-minus option)</label></div>
<div id="chanSettings"></div>
<div class="row">TalkToMe production id for tally (0 = primary) <input id="prod" type="number" min="0" style="width:90px"></div>
<div class="row">Tally mappings, in priority order: one per line, <code>index user-login-name</code> (index 0-based)</div>
<textarea id="tallyMap"></textarea>
<div class="row"><button id="save">Save settings</button><span id="saveMsg" class="muted"></span></div>
<div class="row">TalkToMe API key (write-only) <input id="apiKey" type="password" autocomplete="off" style="width:280px"><button id="saveKey">Set key</button><span id="keyMsg" class="muted"></span></div>
<div class="row"><a href="/api/v1/config/export">Export configuration</a></div>
</section>
</main>
<script>
const $=id=>document.getElementById(id);
const esc=s=>String(s??'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));
const db=v=>v<=-119?'–':v.toFixed(1)+' dB';
let loaded=false;
async function talk(id,action){await fetch('/api/v1/ports/'+encodeURIComponent(id)+'/talk',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({action})});refresh();}
function render(s){
  const cls=s.announced?'ok':'bad';
  $('summary').innerHTML=`<span class="${cls}">${s.announced?'announced':'not announced'}</span> · TalkToMe ${esc(s.talktome_version||'?')}${s.talktome_untested?' <span class="warn">(newer than tested)</span>':''} · events ${esc(s.events_mode)} · v${esc(s.version)}`;
  $('bridge').innerHTML=`<table><tr><th>Bridge id</th><td>${esc(s.bridge_id)}</td></tr><tr><th>Name</th><td>${esc(s.bridge_name)}</td></tr>
  <tr><th>TalkToMe</th><td>${esc(s.talktome_url)}</td></tr><tr><th>API key / token</th><td>${s.api_key_set?'key set':'<span class="warn">no key</span>'} · ${s.token_set?'token held':'no token'}</td></tr>
  <tr><th>Event mode</th><td>${esc(s.events_mode)} (setting ${esc(s.events_mode_setting)})${s.events_mode_reason?' – fell back: '+esc(s.events_mode_reason):''}</td></tr>
  <tr><th>RTP receive ports</th><td>${s.rtp_ports_in_use} of ${s.rtp_ports_pool} in use</td></tr>
  ${s.error?`<tr><th>Error</th><td class="bad">${esc(s.error)}</td></tr>`:''}</table>`;
  if(s.ports.length){
    $('ports').innerHTML=`<table><tr><th>Port</th><th>State</th><th>Channels</th><th>Talk</th><th>Levels</th><th>Hears</th></tr>`+s.ports.map(p=>{
      const st=p.state==='ready'?'ok':(p.state==='error'?'bad':'warn');
      const hears=p.consumers.map(c=>`${esc(c.speaker||('user '+c.speaker_user_id))}${c.own_port?' (own)':''} <span class="muted">via ${esc(c.via)} · ${c.active?c.jitter_ms.toFixed(0)+' ms':'idle'} · vol ${Math.round(c.gain*100)}%${c.lost?' · lost '+c.lost:''}</span>`).join('<br>')||'<span class="muted">–</span>';
      const talkCell=p.kind==='user'?`<span class="pill ${p.talking?'ok':''}">${p.talking?'talking':'off'}${p.locked?' (latched)':''}</span> <span class="muted">${esc(p.talk_sources)} · ${esc(p.trigger_mode)}</span><div class="row"><button onclick="talk('${esc(p.id)}','on')">On</button><button onclick="talk('${esc(p.id)}','latch')">Latch</button><button onclick="talk('${esc(p.id)}','off')">Off</button></div><div class="muted">to ${p.targets.map(t=>esc(t.name||t.type+' '+t.id)).join(', ')||'no targets'}</div>`:'<span class="pill ok">feed</span>';
      return `<tr><td><b>${esc(p.label)}</b><div class="muted">${esc(p.id)}</div></td><td class="${st}">${esc(p.state)}${p.error?'<div class="bad">'+esc(p.error)+'</div>':''}</td>
      <td>in ${p.input_channel||'–'} · out ${p.output_channel||'–'}${p.input_missing&&p.input_channel?' <span class="warn">no MXL input</span>':''}</td><td>${talkCell}</td>
      <td>in ${db(p.input_db)}<br>out ${db(p.output_db)}</td><td>${hears}${p.addressed_by.length?'<div class="muted">addressed by '+p.addressed_by.map(esc).join(', ')+'</div>':''}</td></tr>`;}).join('')+'</table>';
  } else $('ports').innerHTML='<span class="muted">No ports assigned. Assign users or feeds to this bridge in TalkToMe\'s admin.</span>';
  $('channels').innerHTML=`<table><tr><th>#</th><th>Label</th><th>Talk input (IS-05)</th><th>Return flow</th><th>Return level</th><th>Late in/out</th></tr>`+s.channels.map(c=>`<tr><td>${c.number}</td><td>${esc(c.label||'Channel '+c.number)}</td><td>${c.audio_flow_id?esc(c.audio_flow_id)+(c.input_open?' <span class="ok">open</span>':' <span class="warn">not found</span>'):'<span class="muted">not connected</span>'}</td><td class="muted">${esc(c.return_flow_id)}</td><td>${db(c.return_db??-120)}</td><td>${c.late_in??0} / ${c.late_out??0}</td></tr>`).join('')+'</table>';
  const t=s.tally;
  $('tally').innerHTML=`<div>PGM <b>${esc(t.pgm_user||'–')}</b> · PRV <b>${esc(t.prv_user||'–')}</b> <span class="muted">(production ${t.production_id||'primary'}, ${t.messages} TSL messages)</span></div>`+
   (t.mappings.length?`<table><tr><th>Index</th><th>User</th><th>On air</th></tr>`+t.mappings.map(m=>`<tr><td>${m.index}</td><td>${esc(m.user)}</td><td>${m.pgm?'<span class="bad">PGM</span> ':''}${m.prv?'<span class="ok">PRV</span>':''}</td></tr>`).join('')+'</table>':'<div class="muted">No mappings: the bridge leaves TalkToMe\'s tally alone.</div>')+
   (Object.keys(t.refused).length?'<div class="warn">Refused: '+Object.entries(t.refused).map(([k,v])=>esc(k)+' '+v).join(', ')+'</div>':'');
  if(!loaded){loaded=true;loadSettings();}
}
async function loadSettings(){
  const s=await (await fetch('/api/v1/settings')).json();
  $('excludeOwn').checked=!!s.exclude_own_ports;$('prod').value=s.tally.production_id;
  $('tallyMap').value=s.tally.mappings.map(m=>m.index+' '+m.user).join('\n');
  $('chanSettings').innerHTML='<table><tr><th>#</th><th>Label</th><th>Input channels (1 or 2, e.g. 1,2)</th><th>No MXL input</th></tr>'+s.channels.map(c=>`<tr><td>${c.number}</td><td><input data-n="${c.number}" data-k="label" value="${esc(c.label)}"></td><td><input data-n="${c.number}" data-k="audio_channels" value="${c.audio_channels.join(',')}" style="width:80px"></td><td><select data-n="${c.number}" data-k="no_input"><option value="silence"${c.no_input==='silence'?' selected':''}>send silence</option><option value="pause"${c.no_input==='pause'?' selected':''}>pause</option></select></td></tr>`).join('')+'</table>';
}
$('save').onclick=async()=>{
  const channels={};document.querySelectorAll('[data-n]').forEach(el=>{const n=el.dataset.n;channels[n]=channels[n]||{number:+n};channels[n][el.dataset.k]=el.dataset.k==='audio_channels'?el.value.split(',').map(v=>+v.trim()).filter(Boolean):el.value;});
  const mappings=$('tallyMap').value.split('\n').map(l=>l.trim()).filter(Boolean).map(l=>{const i=l.indexOf(' ');return {index:+l.slice(0,i),user:l.slice(i+1).trim()};});
  const body={exclude_own_ports:$('excludeOwn').checked,channels:Object.values(channels),tally:{production_id:+$('prod').value||0,mappings}};
  const r=await fetch('/api/v1/settings',{method:'PUT',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
  $('saveMsg').textContent=r.ok?'saved':'not saved: '+((await r.json()).error||r.status);
};
$('saveKey').onclick=async()=>{const r=await fetch('/api/v1/talktome/api-key',{method:'PUT',headers:{'Content-Type':'application/json'},body:JSON.stringify({api_key:$('apiKey').value})});$('apiKey').value='';$('keyMsg').textContent=r.ok?'set':'not set: '+((await r.json()).error||r.status);};
async function refresh(){try{render(await (await fetch('/api/v1/status')).json());}catch(e){$('summary').textContent='no answer';}}
refresh();setInterval(refresh,1000);
</script></body></html>
)HTML";
} // namespace ttb
