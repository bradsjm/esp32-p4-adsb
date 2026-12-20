import {render} from 'preact';
import {signal} from '@preact/signals';
import {device,offline,notice,poll,busy,type Info} from './api';
import {SetupWizard,Beast,EthernetIdentity} from './components/SetupWizard';
import {Advanced} from './components/Advanced';
import {Receiver,Rows,db} from './components/Receiver';
import {History,Storage} from './components/History';
import {FirmwareUpdate,Restart} from './components/FirmwareUpdate';
import {Icon} from './components/Icon';
import {activity,cpu,wifi,upload,radio,history,send,chev,pause} from './icons';
import '../style.css';

// Use ordinary links so history, bookmarks and reload work without a router.
const views={Overview:activity,Receiver:radio,Decoder:cpu,Network:wifi,Diagnostics:history,Firmware:upload};
// Match only known routes, including links restored after a restart.
function route(){return (Object.keys(views) as (keyof typeof views)[]).find(k=>location.hash==='#/'+k.toLowerCase())??'Overview'}
// Keep the current route and reading snapshot independent of polling.
const view=signal(route()),frozen=signal<Info|null>(null);
window.addEventListener('hashchange',()=>{
  view.value=route();
  requestAnimationFrame(()=>document.querySelector('h1')?.focus({preventScroll:true}));
});
// Separate local receiver health from WiFi availability.
const conditions={starting:'Starting',waiting:'Waiting for RTL-SDR',running:'Running',degraded:'Degraded',recovering:'Recovering',recovery:'Recovery mode'};
// Translate service codes into short labels.
const causes:Record<string,string>={acquisition:'USB capture',decoder:'Decoder',sender:'Beast sender',network:'Network manager',http:'HTTP service',usb_disabled:'USB disabled',unsupported:'Unsupported SDR',manual:'Manual'};
// Leave unseen events blank.
function age(seconds:number|null){return seconds===null?null:seconds+' s ago'}
// Format byte counts without implying unavailable hardware has zero capacity.
function memory(n:number|null){return n===null?'Unavailable':Math.round(n/1024).toLocaleString()+' KiB'}
// Describe receiver availability separately from WiFi health.
const states={waiting:'Waiting for RTL-SDR',starting:'Starting',streaming:'Streaming',stopping:'Stopping',
  retrying:'Retrying',unsupported:'Unsupported device',paused:'Paused',disabled:'Disabled'};
// Name each driver device profile for the radio details panel.
const profiles:Record<string,string>={blog_v4_r828d:'Blog V4 (R828D)',blog_v4l_r828s:'Blog V4 Lite (R828S)',blog_v3_r820t2:'Blog V3 (R820T2)',nooelec_smart_v5_r820t2:'Nooelec NESDR SMArt V5 (R820 family)',e4000_experimental:'Nooelec XTR (E4000)'};

// Link each reading to the control or diagnostic that explains it.
function Service({to,icon,name,value}:{to:string;icon:string;name:string;value:string}){
  return <a class="service" href={'#/'+to}><Icon i={icon}/><span>{name}</span><strong>{value}</strong><Icon i={chev}/></a>;
}
// Lead with observed traffic, not since-boot totals or experimental candidates.
function Overview({d}:{d:Info}){
  // Show a missing observation differently from a quiet interval.
  const rx=d.receiver,dsp=rx.decoder,s=dsp.traffic,b=d.beast;
  return <><section><div class="pair"><h2>Reception now</h2><span>{states[rx.state]}</span></div>
    {s?<><div class="stats live"><div>Messages<b>{s.messages_s.toFixed(1)} <small>/s</small></b>Mode S</div>
      <div>Positions<b>{s.positions_s.toFixed(1)} <small>/s</small></b>DF17 airborne</div>
      <div>Aircraft<b>{s.aircraft_minute===undefined?'…':s.aircraft_minute??'N/A'}</b>Last full minute</div></div>
      <small>Rates cover {s.seconds.toFixed(1)} seconds. {s.aircraft_minute===undefined?'Counting aircraft for the first minute of samples.':s.aircraft_minute===null?'Too many aircraft addresses to count reliably.':'Aircraft need two DF17 messages in the same minute.'}</small></>:
      <p>{!rx.shadow_enabled?'Enable monitoring in Receiver for live rates.':'Waiting for continuous samples.'}</p>}
  </section>
  {d.history&&<History log={d.history}/>}
  <section><h2>Services</h2>
    <Service name="Receiver" to="receiver" icon={radio} value={rx.measured_sps.toLocaleString()+' pairs/s · '+db(rx.gain_tenth_db)}/>
    <Service name="Decoder" to="decoder" icon={cpu} value={!dsp.available?'Unavailable':dsp.active?'Decoding':'Waiting for samples'}/>
    {b&&<Service name="Beast output" to="network" icon={send} value={!b.available?'Unavailable':!b.enabled?'Off':b.connected?b.host+':'+b.port:!dsp.active?'Waiting for samples':'Connecting…'}/>}
    {d.transport==='ethernet'
      ?<Service name="Ethernet" to="network" icon={wifi} value={d.ip??'Waiting for address…'}/>
      :<Service name="WiFi" to="network" icon={wifi} value={d.ip?d.ssid+' · '+d.ip:'Reconnecting…'}/>}
  </section></>;
}

// Separate interval history and service health from cumulative fault counts.
function Diagnostics({d,live}:{d:Info;live:Info}){
  // Read counters from one diagnostics snapshot.
  const h=d.health,rx=d.receiver,dsp=rx.decoder,feed=d.beast;
  return <><section><div class="pair"><h2>Since restart</h2><span>{Math.floor(d.uptime_s/3600)} h {Math.floor(d.uptime_s/60)%60} min</span></div>
    <div class="stats"><div>Beast connections<b>{feed?.connections??'N/A'}</b></div><div>Records lost<b>{feed?.lost.toLocaleString()??'N/A'}</b></div><div>Dropped blocks<b>{dsp.dropped.toLocaleString()}</b></div></div>
    {h&&<details><summary>Health and restarts</summary><Rows values={{'Receiver state':conditions[h.state],...(h.reason&&{'Affected service':causes[h.reason]}),
      'Last restart':h.last_restart_reason?causes[h.last_restart_reason]:null,'Last sample':age(h.sample_age_s),'Last decoded block':age(h.decode_age_s),
      'Last Beast send':age(h.send_age_s),'Consecutive failures':h.failure_streak,'Automatic restarts':h.automatic_restarts,'Link disconnects':d.station_disconnects??null}}/></details>}
    <details><summary>USB capture</summary><Rows values={{Streams:rx.streams,Disconnects:rx.disconnects,Retries:rx.retries,'Sequence gaps':rx.gaps,
        'Short blocks':rx.short_blocks,'Invalid blocks':rx.invalid_blocks,'USB errors':rx.usb_errors,
        Overruns:rx.overruns,'Last error code':rx.last_error}}/></details>
    <details><summary>Decoder</summary><Rows values={{'DF17/18 frames':dsp.df17_18.toLocaleString(),'Mode S frames':dsp.frames.toLocaleString(),
      'Decoded blocks':dsp.blocks.toLocaleString(),'Peak queue depth':dsp.queue_peak,'Mean per block':dsp.mean_us===null?null:dsp.mean_us+' µs','Peak per block':dsp.blocks?dsp.peak_us+' µs':null}}/></details>
    {feed&&<details><summary>Beast output</summary><Rows values={{'TCP attempts':feed.attempts,'Records sent':feed.sent.toLocaleString(),
      'Records queued now':feed.queued,'Peak records queued':feed.peak}}/></details>}
  </section>
  <details class="panel"><summary>Device and memory</summary><Rows values={{'P4 revision':(d.revision/100).toFixed(2),'CPU frequency':d.cpu_mhz+' MHz',...(d.transport==='ethernet'?{'Ethernet MAC':d.mac}:{'Coprocessor firmware':d.coprocessor_version,'Station MAC':d.mac}),'Reset reason (IDF)':d.reset_reason,'ESP-IDF':d.idf,'ELF SHA-256':d.elf_sha256}}/>
      <Rows values={{'Free internal memory':memory(d.heap_free),'Minimum free':memory(d.heap_min),'Largest block':memory(d.heap_largest),'Free PSRAM':memory(d.psram_free),'Total PSRAM':memory(d.psram_total),Flash:memory(d.flash)}}/></details>
  {live.history&&<Storage log={live.history}/>}
  <Restart info={live}/></>;
}

// Preserve setting drafts across routes. Remount them on device reboot or setup.
function Dashboard({live}:{live:Info}){
  // Freeze displayed readings only. Always enforce current firmware locks.
  const d=frozen.value??live,rx=d.receiver,dsp=rx.decoder,h=d.health;
  // Paused readings cannot be used to overwrite newer settings.
  const locked=live.trial||live.health?.state==='recovery'||!!frozen.value;
  // Keep controls mounted while switching views, without fetching hidden history.
  const current=view.value;
  return <>
    {h&&h.state!=='running'&&current!=='Diagnostics'&&<a class="warning" href="#/diagnostics">{conditions[h.state]}{h.reason?' · '+causes[h.reason]:''}</a>}
    {current==='Overview'&&<Overview d={d}/>}
    <div hidden={current!=='Receiver'}>
      <Receiver rx={rx} saved={d.saved_gain} locked={locked}/>
        <details class="panel"><summary>Radio details <small>{states[rx.state]}</small></summary>
          <Rows values={{'USB device':rx.present?'Attached':'Not detected',Profile:profiles[rx.profile??'']??rx.profile,
            Frequency:rx.frequency_hz/1e6+' MHz','Sample rate':rx.measured_sps.toLocaleString()+' pairs/s','Target rate':rx.target_sps.toLocaleString()+' pairs/s'}}/></details>
    </div>
    <div hidden={current!=='Decoder'}><Advanced decoder={dsp} options={dsp.options} locked={locked}/></div>
    <div hidden={current!=='Network'}>
      {d.beast&&<Beast feed={d.beast} locked={locked}/>}
      {d.transport==='ethernet'
        ?<section><h2>Ethernet</h2><Rows values={{Link:d.link?'Connected':'No cable','IP address':d.ip,Hostname:d.hostname}}/>
          <details><summary>Device name</summary>
            <EthernetIdentity info={live} locked={locked||!!frozen.value}/></details></section>
        :<section><h2>Wi-Fi</h2><Rows values={{'Wi-Fi network':d.ssid,Channel:d.channel,Signal:d.rssi===null?null:d.rssi+' dBm','IP address':d.ip}}/>
          <details><summary>Wi-Fi and device name</summary><p>Changing either name reconnects Wi-Fi.</p>
            <SetupWizard info={live} finish={home} paused={!!frozen.value}/></details></section>}
    </div>
    {current==='Diagnostics'&&<Diagnostics d={d} live={live}/>}
    {current==='Firmware'&&<FirmwareUpdate info={live}/>}
  </>;
}
// After confirmation the new network becomes the receiver's home address.
function home(){location.hash='/overview'}
// The live connection, setup and trial warnings always override a paused snapshot.
function App(){
  // Keep one snapshot for this render.
  const d=device.value;
  if(!d)return <main aria-live="polite">{offline.value?'No response. Retrying…':'Connecting…'}</main>;
  // Setup is also required after a network change moves the browser to a new origin.
  const setup=!d.configured||!!d.stage;
  if(frozen.value&&(setup||frozen.value.boot_id!==d.boot_id))frozen.value=null;
  return <><a class="skip" href="#content" onClick={e=>{e.preventDefault();document.querySelector('h1')?.focus()}}>Skip to content</a>
    <header><span class="logo"><Icon i={radio}/></span><div><strong>{d.name}</strong><p>{d.hostname}.local</p></div>
      {!setup&&<button class="pause" disabled={busy.value&&!frozen.value} onClick={()=>frozen.value=frozen.value?null:d}>{!frozen.value&&<Icon i={pause}/>}{frozen.value?'Resume readings':'Pause readings'}</button>}
    </header>
    {!setup&&<nav aria-label="Receiver pages">{Object.entries(views).map(([name,icon])=><a key={name} href={'#/'+name.toLowerCase()} aria-current={view.value===name?'page':undefined}><Icon i={icon}/>{name}</a>)}</nav>}
    <main><h1 id="content" tabIndex={-1}>{setup?'Set up receiver':view.value}</h1>
      {offline.value&&<p role="alert">Connection lost. Retrying…</p>}
      {d.error&&<p role="alert">{d.error}</p>}
      {notice.value&&<p role="status">{notice.value}</p>}
      {d.trial&&<p role="status">Trial firmware. Keep the upload page open until it confirms the update.</p>}
      {frozen.value&&<p role="status">Readings paused. Resume to edit settings.</p>}
      {setup?<SetupWizard info={d} finish={home}/>:<Dashboard key={d.boot_id} live={d}/>}
    </main></>;
}
render(<App/>,document.getElementById('app')!);
void poll();
