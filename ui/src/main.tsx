import {render,type ComponentChildren} from 'preact';
import {signal} from '@preact/signals';
import {device,offline,notice,poll,busy,type Info,type Reading} from './api';
import {SetupWizard,Beast,EthernetIdentity} from './components/SetupWizard';
import {Advanced} from './components/Advanced';
import {Receiver,Rows,Stat,counts} from './components/Receiver';
import {History,SignalHistory,Storage} from './components/History';
import {FirmwareUpdate,Restart,operation} from './components/FirmwareUpdate';
import {LiveTrend} from './components/LiveTrend';
import {SignalPath,STALE,State,ago,currentFault,stages,summarize,symbols} from './components/SignalPath';
import {SavedWifi} from './components/WifiPicker';
import {EthernetAddress} from './components/EthernetAddress';
import {BandForm,SavedBand} from './components/WifiBand';
import {OutputNow,WifiLink} from './components/LinkHealth';
import {Monitoring} from './components/Monitoring';
import {Icon} from './components/Icon';
import {activity,cpu,wifi,upload,radio,history,pause,play} from './icons';
import '../style.css';

// Use ordinary links so history, bookmarks and reload work without a router.
const views={Overview:activity,Receiver:radio,Decoder:cpu,Network:wifi,Diagnostics:history,Firmware:upload};
// Match only known routes, including links restored after a restart.
function route(){return (Object.keys(views) as (keyof typeof views)[]).find(k=>location.hash==='#/'+k.toLowerCase())??'Overview'}
// Keep the current route and reading snapshot independent of polling.
const view=signal(route()),frozen=signal<Reading|null>(null);
// Age the displayed reading even when no response arrives.
const clock=signal(Date.now());
function tick(){clock.value=Date.now()}
setInterval(tick,1000);
// Browsers slow timers in hidden tabs, so correct the age before the user reads it.
document.addEventListener('visibilitychange',tick);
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

// Warn when the processor runs hot. The limits are monitoring thresholds, not manufacturer ratings.
function Heat({celsius:t}:{celsius:number|null}){
  // Firmware without a sensor reading supplies no value.
  if(t==null||t<70)return null;
  // Reserve the fault tone for the highest severity. Its text needs the plain panel for contrast.
  const tone=t>=90?'bad':'warn';
  return <a class={tone==='bad'?'panel bad':'warning'} href="#/diagnostics"><strong class={'state '+tone}><Icon i={symbols[tone]}/>P4 die temperature {t>=90?'critical':t>=80?'warning':'elevated'}: {t.toFixed(1)+'\u00a0°C'}</strong>
    <p>Check the airflow around the receiver.</p></a>;
}
// Lead with observed traffic, not since-boot totals or experimental candidates.
function Overview({reading,stale}:{reading:Reading;stale:boolean}){
  // Show a missing observation differently from a quiet interval.
  const d=reading.info,rx=d.receiver,s=rx.decoder.traffic;
  return <><SignalPath reading={reading} now={stale?reading.receivedAt:clock.value} stale={stale}/>
  <div class={stale?'cols stale':'cols'}><section><h2>{stale?'Last reception reading':'Reception now'}</h2>
    {s?<><div class="stats live"><Stat label="Messages" value={s.messages_s.toFixed(1)} unit="/s" note="Mode S"/>
      <Stat label="Positions" value={s.positions_s.toFixed(1)} unit="/s" note="DF17 airborne"/>
      <Stat label="Aircraft" value={s.aircraft_minute===undefined?'…':s.aircraft_minute} note="Last full minute"/></div>
      <small>Rates cover {s.seconds.toFixed(1)} seconds. {s.aircraft_minute===undefined?'Counting aircraft for the first minute of samples.':s.aircraft_minute===null?'Too many aircraft addresses to count reliably.':'Aircraft need two DF17 messages in the same minute.'}</small></>:
      <p>{!rx.shadow_enabled?<a href="#/receiver">Enable monitoring in Receiver for live rates.</a>:'Waiting for continuous samples.'}</p>}
  </section><LiveTrend reading={reading} stale={stale}/></div>
  {d.history&&<History log={d.history} boot={d.boot_id} rate={stale?null:s?.messages_s??null}/>}</>;
}

// Keep a stored panic separate from the current boot.
function Crash({crash:c,digest}:{crash:NonNullable<Info['last_crash']>;digest:string}){
  // Program counters resolve only against the build that crashed.
  const same=c.elf_sha256===digest;
  return <details class="panel"><summary>Last recorded crash <small>{same?'Running build':'Different build'}</small></summary>
    <p>This record can be from an earlier start.</p>
    <Rows values={{'Build (ELF SHA-256)':c.elf_sha256,'Reset reason (IDF)':c.reset_reason,'First core':c.first_core,'Stored in flash':c.persisted?'Yes':'No',
      'Core 0 trace':c.core0?.join(' ')||null,'Core 1 trace':c.core1?.join(' ')||null}}/></details>;
}
// Separate interval history and service health from cumulative fault counts.
function Diagnostics({d,live,stale}:{d:Info;live:Info;stale:boolean}){
  // Read counters from one diagnostics snapshot.
  const h=d.health,rx=d.receiver,dsp=rx.decoder;
  return <div class={stale?'stale':undefined}><section><div class="pair"><h2>Since restart</h2><span>{Math.floor(d.uptime_s/3600)} h {Math.floor(d.uptime_s/60)%60} min</span></div>
    <div class="stats"><Stat label="USB disconnects" value={rx.disconnects.toLocaleString()}/><Stat label="Dropped blocks" value={dsp.dropped.toLocaleString()}/><Stat label="Link disconnects" value={d.station_disconnects?.toLocaleString()}/></div>
    {h&&<details><summary>Health and restarts <small>{conditions[h.state]}{h.reason?', '+(causes[h.reason]??h.reason):''}. {counts([[h.automatic_restarts,'automatic restarts'],[d.station_disconnects,'link disconnects']])}</small></summary><Rows values={{'Receiver state':conditions[h.state],...(h.reason&&{'Affected service':causes[h.reason]}),
      'Last restart':h.last_restart_reason?causes[h.last_restart_reason]:null,'Last sample':age(h.sample_age_s),'Last decoded block':age(h.decode_age_s),
      'Last Beast send':age(h.send_age_s),'Consecutive failures':h.failure_streak,'Automatic restarts':h.automatic_restarts,'Link disconnects':d.station_disconnects??null}}/></details>}
    <details><summary>USB capture <small>{states[rx.state]}. {counts([[rx.disconnects,'disconnects'],[rx.retries,'retries'],[rx.gaps,'gaps'],[rx.short_blocks,'short blocks'],[rx.invalid_blocks,'invalid blocks'],[rx.usb_errors,'USB errors'],[rx.overruns,'overruns']])}</small></summary><Rows values={{Streams:rx.streams,Disconnects:rx.disconnects,Retries:rx.retries,'Sequence gaps':rx.gaps,
        'Short blocks':rx.short_blocks,'Invalid blocks':rx.invalid_blocks,'USB errors':rx.usb_errors,
        Overruns:rx.overruns,'Last error code':rx.last_error}}/></details>
    <details><summary>Decoder <small>{!dsp.available?'Unavailable':dsp.active?'Decoding':'Waiting for samples'}. {counts([[dsp.dropped,'dropped blocks']])}</small></summary><Rows values={{'DF17/18 frames':dsp.df17_18.toLocaleString(),'Mode S frames':dsp.frames.toLocaleString(),
      'Decoded blocks':dsp.blocks.toLocaleString(),'Peak queue depth':dsp.queue_peak,'Mean per block':dsp.mean_us===null?null:dsp.mean_us+' µs','Peak per block':dsp.blocks?dsp.peak_us+' µs':null}}/></details>
  </section>
  <details class="panel"><summary>Device and memory</summary><Rows values={{'P4 revision':(d.revision/100).toFixed(2),'CPU frequency':d.cpu_mhz+' MHz',
      'P4 die temperature':d.die_temperature_c==null?null:d.die_temperature_c.toFixed(1)+' °C',
      ...(d.transport==='ethernet'?{'Ethernet MAC':d.mac}:{'Coprocessor firmware':d.coprocessor_version,'Station MAC':d.mac}),'Reset reason (IDF)':d.reset_reason,'ESP-IDF':d.idf,'ELF SHA-256':d.elf_sha256}}/>
      <Rows values={{'Free internal memory':memory(d.heap_free),'Minimum free':memory(d.heap_min),'Largest block':memory(d.heap_largest),'Free PSRAM':memory(d.psram_free),'Total PSRAM':memory(d.psram_total),Flash:memory(d.flash)}}/></details>
  {d.last_crash&&<Crash crash={d.last_crash} digest={d.elf_sha256}/>}
  {live.history&&<Storage log={live.history}/>}
  <Restart info={live}/></div>;
}

// Show the wired link with its settings. It has no signal or gateway measurements.
function Ethernet({reading,now,stale,children}:{reading:Reading;now:number;stale:boolean;children:ComponentChildren}){
  // The network stage names the state and the next check.
  const d=reading.info,stage=stages(reading,now)[2];
  return <section><div class="pair"><h2>Ethernet</h2><State stage={stage} stale={stale}/></div>
    {!stale&&stage.help&&<p>{stage.help}</p>}
    <Rows values={{'IP address':d.ip,Hostname:d.hostname}}/>
    <details><summary>Device name</summary>{children}</details></section>;
}

// Offer direct edits only when the station cannot be running.
function WifiSettings({info,locked}:{info:Info;locked:boolean}){
  return <section><h2>Wi-Fi settings</h2>
    {info.ethernet&&<p>Disconnect Ethernet and restart to use Wi-Fi.</p>}
    <SavedWifi info={info} locked={locked}/>
    {info.wifi_band&&<SavedBand band={info.wifi_band} locked={locked}/>}
  </section>;
}
// Preserve setting drafts across routes. Remount them on device reboot or setup.
function Dashboard({live,shown,stale}:{live:Info;shown:Reading;stale:boolean}){
  // Freeze displayed readings only. Always enforce current firmware locks.
  const d=shown.info,rx=d.receiver,dsp=rx.decoder;
  // Paused readings cannot be used to overwrite newer settings.
  const locked=live.trial||live.health?.state==='recovery'||!!frozen.value;
  // Keep controls mounted while switching views, without fetching hidden history.
  const current=view.value,old=stale?'stale':undefined;
  // Judge an old reading at its own time.
  const now=stale?shown.receivedAt:clock.value;
  return <>
    {current==='Overview'&&<Overview reading={shown} stale={stale}/>}
    <div class={old} hidden={current!=='Receiver'}>
      <Receiver reading={shown} stale={stale} locked={locked}/>
        <details class="panel"><summary>Radio details <small>{states[rx.state]}</small></summary>
          <Rows values={{'USB device':rx.present?'Attached':'Not detected',Profile:profiles[rx.profile??'']??rx.profile,
            'Declared USB current limit':rx.usb_max_power_ma==null?null:rx.usb_max_power_ma+' mA',
            Frequency:rx.frequency_hz/1e6+' MHz','Sample rate':rx.measured_sps.toLocaleString()+' pairs/s','Target rate':rx.target_sps.toLocaleString()+' pairs/s'}}/></details>
    </div>
    <div class={old} hidden={current!=='Decoder'}><Advanced decoder={dsp} options={dsp.options} locked={locked}/></div>
    <div class={old} hidden={current!=='Network'}><div class="cols">
      <div>{d.beast&&<><OutputNow reading={shown} now={now} stale={stale}/><Beast feed={d.beast} locked={locked||stale}/></>}
        <Monitoring info={live} locked={locked||stale}/></div>
      {d.transport==='ethernet'
        ?<div><Ethernet reading={shown} now={now} stale={stale}>
          <EthernetIdentity info={live} locked={locked||stale}/></Ethernet>
          {live.ethernet&&<EthernetAddress info={live} locked={locked||stale}/>}
          {live.coprocessor_target&&<WifiSettings info={live} locked={locked||stale}/>}
        </div>
        :<div><WifiLink reading={shown} now={now} stale={stale}/>
          <section><h2>Wi-Fi settings</h2>
          <BandForm info={live} actual={stale||!d.ip?null:d.band} locked={locked||stale||!!live.roaming?.active}/>
          <details><summary>Wi-Fi and device name</summary><p>Changing either name reconnects Wi-Fi.</p>
            <SetupWizard info={live} finish={home} paused={locked||stale}/></details></section>
          {live.ethernet&&<EthernetAddress info={live} locked={locked||stale}/>}
        </div>}</div></div>
    {current==='Network'&&d.transport==='wifi'&&d.history&&<SignalHistory log={d.history} boot={d.boot_id}/>}
    {current==='Diagnostics'&&<Diagnostics d={d} live={live} stale={stale}/>}
    {current==='Firmware'&&<FirmwareUpdate info={live}/>}
  </>;
}
// After confirmation the new network becomes the receiver's home address.
function home(){location.hash='/overview'}
// A confirmed band returns to the page that changed it.
function network(){location.hash='/network'}
// The live connection, setup and trial warnings always override a paused snapshot.
function App(){
  // Keep one reading for this render.
  const current=device.value;
  if(!current)return <main aria-live="polite">{offline.value?'No response. Retrying…':'Connecting…'}</main>;
  // Setup is also required after a network change moves the browser to a new origin.
  const d=current.info,manual=d.transport==='wifi'&&d.setup_override;
  // An unconfigured Wi-Fi station does not prevent a wired first boot.
  const setup=d.transport==='wifi'&&(manual||!d.configured||!!d.stage);
  if(frozen.value&&(setup||frozen.value.info.boot_id!==d.boot_id))frozen.value=null;
  // Pause the snapshot, its age and its trend together.
  const shown=frozen.value??current,now=clock.value,paused=!!frozen.value;
  // A long operation suspends polling without a connection error, so also check the age.
  const stale=paused||offline.value||now-shown.receivedAt>STALE;
  // Direct setup forms obey the same write locks as the dashboard.
  const locked=stale||d.trial||d.health?.state==='recovery'||!!d.stage;
  // A finished or failed operation no longer describes the receiver.
  const op=operation.value?.error===null?operation.value:null;
  // Judge the receiver from the live reading and describe measurements from the shown reading.
  const status=summarize(shown,current,now,{operation:op&&op.label,offline:offline.value,paused});
  // Raise live warnings only from a current reading, even while the display is paused.
  const fresh=!setup&&!op&&!offline.value&&now-current.receivedAt<=STALE;
  // Give the action for a current fault unless the page already shows it.
  const problem=fresh?currentFault(d):null;
  return <><a class="skip" href="#content" onClick={e=>{e.preventDefault();document.querySelector('h1')?.focus()}}>Skip to content</a>
    <header><span class="logo"><Icon i={radio}/></span><div><strong>{d.name}</strong><p>{d.hostname}.local</p></div>
      {!setup&&<button class="pause" disabled={busy.value&&!paused} aria-label={paused?'Resume readings':'Pause readings'} title={paused?'Resume readings':'Pause readings'}
        onClick={()=>frozen.value=paused?null:current}><Icon i={paused?play:pause}/></button>}
      {!setup&&<div class={'status '+status.tone}><Icon i={symbols[status.tone]}/><span>{status.to?<a href={'#/'+status.to}>{status.text}</a>:status.text}{stale&&<small>Last reading {ago(now-shown.receivedAt)}</small>}</span></div>}
    </header>
    {!setup&&<nav aria-label="Receiver pages">{Object.entries(views).map(([name,icon])=><a key={name} href={'#/'+name.toLowerCase()} aria-current={view.value===name?'page':undefined}><Icon i={icon}/>{name}</a>)}</nav>}
    <main class={setup?'narrow':undefined}><h1 id="content" tabIndex={-1}>{!setup?view.value:d.wifi_band_pending?'Network':'Set up receiver'}</h1>
      {offline.value&&!d.wifi_band_pending&&<p role="alert">No response from the receiver. Check its power and network. Retrying…</p>}
      {d.error&&<p role="alert">{d.error}</p>}
      {op&&<p role="status">{op.label}. {op.steps.length?'Step '+(op.step+1)+' of '+op.steps.length+': '+op.steps[op.step]+'. ':''}Keep this page open.</p>}
      {notice.value&&<p role="status">{notice.value}</p>}
      {d.trial&&<p role="status">Verifying firmware update. Wait for the upload page or OTA script to confirm it.</p>}
      {paused&&<p role="status">Resume readings to edit settings.</p>}
      {problem&&(paused||problem.stage===undefined||!(view.value==='Overview'||view.value==='Network'&&problem.stage>1))&&<a class="warning" href={'#/'+problem.to}>{problem.help}</a>}
      {fresh&&view.value==='Overview'&&<Heat celsius={d.die_temperature_c}/>}
      {manual?<div key={d.boot_id}>
        <p>Restart to leave this hotspot and use the saved settings.</p>
        <WifiSettings info={d} locked={locked}/>
        {d.ethernet&&<EthernetAddress info={d} locked={locked}/>}
        <Restart info={d}/>
      </div>:setup?<>
        <SetupWizard info={d} paused={stale} finish={d.wifi_band_pending?network:home}/>
        {!d.stage&&d.ethernet&&<EthernetAddress info={d} locked={locked}/>}
      </>:<Dashboard key={d.boot_id} live={d} shown={shown} stale={stale}/>}
    </main></>;
}
render(<App/>,document.getElementById('app')!);
void poll();
