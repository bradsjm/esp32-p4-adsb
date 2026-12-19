import {render} from 'preact';
import {signal} from '@preact/signals';
import {device,offline,notice,poll,busy,saveBeast,setGain} from './api';
import {SetupWizard} from './parts/SetupWizard';
import {Advanced} from './parts/Advanced';
import {History} from './parts/History';
import {FirmwareUpdate} from './parts/FirmwareUpdate';
import {Icon} from './parts/Icon';
import {activity,cpu,wifi,upload} from './icons';
import '../style.css';

// Only show services included in the management build.
const views={Status:activity,Network:wifi,System:cpu,Advanced:activity,Firmware:upload};
// Keep the selected view while metrics refresh.
const view=signal<keyof typeof views>('Status');
// Separate local receiver health from WiFi availability.
const conditions={starting:'Starting',waiting:'Waiting for RTL-SDR',running:'Running',degraded:'Degraded',recovering:'Recovering',recovery:'Recovery mode'};
// Translate service codes into short labels.
const causes:Record<string,string>={acquisition:'USB capture',decoder:'Decoder',sender:'Beast sender',network:'WiFi manager',http:'HTTP service',usb_disabled:'USB disabled',unsupported:'Unsupported SDR',manual:'Manual'};
// Leave unseen events blank.
function age(seconds:number|null){return seconds===null?null:seconds+' s ago'}
// Format byte counts without implying unavailable hardware has zero capacity.
function memory(n:number|null){return n===null?'—':Math.round(n/1024).toLocaleString()+' KiB'}
// Render live readings with explicit units.
function Rows({values}:{values:Record<string,string|number|null>}){
  return <section>{Object.entries(values).map(([key,value])=><div class="row" key={key}><span>{key}</span><strong>{value??'—'}</strong></div>)}</section>;
}
// Describe receiver availability separately from WiFi health.
const states={waiting:'Waiting for RTL-SDR',starting:'Starting',streaming:'Streaming',stopping:'Stopping',
  retrying:'Retrying',unsupported:'Unsupported device',paused:'Paused',disabled:'Disabled'};
// Setup takes precedence when the browser reconnects through a new origin.
function App(){
  // Use a single snapshot for all values in this render.
  const d=device.value;
  if(!d)return <main aria-live="polite">{offline.value?'No response. Retrying…':'Connecting…'}</main>;
  // Omit receiver rows if the device returns to management-only firmware.
  const rx=d.receiver;
  // Show supervisor data only on builds that publish it.
  const h=d.health;
  // Reuse the same units and status on both pages.
  const live=rx&&{'RTL-SDR':states[rx.state],'Sample rate':rx.measured_sps.toLocaleString()+' pairs/s'};
  // Older receiver builds do not expose the decoder.
  const dsp=rx?.decoder;
  // Hide rolling values until a complete observation is available.
  const shadow=dsp?.shadow;
  // Describe the threshold that selected the next single step.
  const reason={hold:'Hold',quiet:'Quiet channel',noisy:'High noise',loud:'Loud signal',severe:'Severe overload'};
  // Keep a quiet channel distinct from an idle worker.
  const decoding=dsp&&{Decoder:!dsp.available?'Unavailable':dsp.active?'Decoding':'Waiting for samples',
    'DF17/18 frames':dsp.df17_18.toLocaleString(),
    ...(shadow&&{'Mode S messages/s':shadow.messages_s.toFixed(1),'DF17 airborne positions/s':shadow.positions_s.toFixed(1)})};
  // Keep older firmware usable after an OTA rollback.
  const feed=d.beast;
  // Separate disabled forwarding from connection loss and missing samples.
  const forwarding=feed&&{'Beast output':!feed.available?'Unavailable':!feed.enabled?'Off':
    feed.connected?'Connected':!dsp?.active?'Waiting for samples':'Connecting…'};
  // Restore the pending setup after DHCP.
  const setup=!d.configured||!!d.stage;
  // Return to status if rollback removes support for decoder controls.
  const current=view.value==='Advanced'&&!dsp?.options?'Status':view.value;
  return <main>
    <header><Icon i={activity}/><div><strong>{d.name}</strong><p>{d.hostname}.local</p></div></header>
    {!setup&&<nav>{(Object.keys(views) as (keyof typeof views)[]).filter(key=>key!=='Advanced'||dsp?.options).map(key=><button aria-pressed={current===key} onClick={()=>view.value=key}><Icon i={views[key]}/>{key}</button>)}</nav>}
    <h1>{setup?'Set up receiver':current}</h1>
    {offline.value&&<p role="alert">Connection lost. Retrying…</p>}
    {d.error&&<p role="alert">{d.error}</p>}
    {notice.value&&<p role="status">{notice.value}</p>}
    {d.trial&&<p role="status">Trial firmware. Keep the upload page open until it confirms the update.</p>}
    {setup||view.value==='Network'?<>
      {!setup&&feed&&<form key={feed.host+':'+feed.port+':'+feed.enabled} onSubmit={e=>{
        e.preventDefault();
        // The primary action always saves with output off. Starting requires an explicit click.
        const fields=new FormData(e.currentTarget);
        // Only an explicit startup choice grants forwarding after a reboot.
        const action=e.submitter?.getAttribute('value');
        void saveBeast(String(fields.get('host')).trim(),Number(fields.get('port')),action==='start'||action==='resume',
          feed.saved===undefined?undefined:action!=='start');
      }}><fieldset disabled={busy.value||offline.value||d.trial||!feed.available}>
        <h2>Ultrafeeder · Beast output</h2>
        <p>{forwarding?.['Beast output']} · After restart: {feed.saved===null?'unknown':feed.saved?.enabled?
          feed.saved.host+':'+feed.saved.port:'off'}</p>
        <label>Server IPv4 address<input name="host" maxLength={15} defaultValue={feed.host}/></label>
        <label>TCP port<input name="port" type="number" min={1} max={65535} required defaultValue={feed.port}/></label>
        <footer><button>{feed.enabled?'Save and stop':'Save with output off'}</button>
          <button value="start">{feed.saved===undefined?'Save and start':'Start for this boot'}</button>
          {feed.saved!==undefined&&<button class="primary" value="resume">Start now and on boot</button>}</footer>
      </fieldset></form>}
      <SetupWizard info={d} finish={()=>view.value='Status'}/></>:
      current==='Advanced'&&dsp?.options?<Advanced key={d.boot_id} decoder={dsp} options={dsp.options} locked={d.trial||h?.state==='recovery'}/>:
      view.value==='Firmware'?<FirmwareUpdate info={d}/>:
      view.value==='System'?<>
      {h&&<Rows values={{'Consecutive failures':h.failure_streak,'Automatic restarts':h.automatic_restarts,
        'WiFi disconnects':d.station_disconnects??null,'Previous firmware':d.previous}}/>}
      {d.history&&<History key={d.boot_id} log={d.history}/>}
      {rx&&<Rows values={{...live,'USB device':rx.present?'Attached':'Not detected',
        Profile:rx.profile==='blog_v3_r820t2'?'Blog V3 (R820T2)':rx.profile,
        Frequency:rx.frequency_hz/1e6+' MHz','Target rate':rx.target_sps.toLocaleString()+' pairs/s',
        Gain:rx.gain_tenth_db===null?null:rx.gain_tenth_db/10+' dB',
        Streams:rx.streams,Disconnects:rx.disconnects,Retries:rx.retries,'Sequence gaps':rx.gaps,
        'Short blocks':rx.short_blocks,'Invalid blocks':rx.invalid_blocks,'USB errors':rx.usb_errors,
        Overruns:rx.overruns,'Last error code':rx.last_error}}/>}
      {rx?.requested_tenth_db!==undefined&&<form key={rx.requested_tenth_db+':'+rx.shadow_enabled+':'+rx.automatic_enabled} onSubmit={e=>{
        e.preventDefault();
        // Submit both settings together to avoid a second capture interruption.
        const fields=new FormData(e.currentTarget);
        // Automatic operation always starts at the measured 36.4 dB baseline.
        const automatic=fields.get('mode')==='automatic';
        void setGain(automatic?364:Number(fields.get('gain')),fields.get('mode')!=='fixed',automatic,e.submitter?.getAttribute('value')==='save');
      }}><fieldset disabled={busy.value||offline.value||d.trial}>
        <h2>Receiver gain</h2>
        <p>After restart: {d.saved_gain===undefined?'40.2 dB with monitoring':!d.saved_gain?'unknown':
          d.saved_gain.automatic_enabled?'Automatic from 36.4 dB':d.saved_gain.gain_tenth_db/10+' dB'+(d.saved_gain.shadow_enabled?' with monitoring':'')}</p>
        <label>Gain mode<select name="mode" onChange={e=>{
          // Keep the unsubmitted choice local to this form during polling.
          const manual=e.currentTarget.form?.elements.namedItem('gain') as HTMLSelectElement;
          manual.disabled=e.currentTarget.value==='automatic';
        }}>
          <option value="shadow" selected={rx.shadow_enabled&&!rx.automatic_enabled}>Fixed with monitoring</option>
          <option value="fixed" selected={!rx.shadow_enabled}>Fixed</option>
          {rx.automatic_enabled!==undefined&&<option value="automatic" selected={rx.automatic_enabled}
            disabled={!rx.automatic_enabled&&!rx.automatic_available}>Automatic</option>}
        </select></label>
        {rx.automatic_enabled!==undefined&&<p>Automatic gain starts at 36.4 dB and adjusts between 33.8 and 40.2 dB. It requires a connected V3.</p>}
        <label>Fixed gain<select name="gain" disabled={rx.automatic_enabled}>
          {(rx.gains_tenth_db??[386,402]).map(gain=><option key={gain} value={gain} selected={rx.requested_tenth_db===gain}>{(gain/10).toFixed(1)} dB</option>)}
        </select></label>
        {rx.automatic&&<Rows values={{'Automatic gain':rx.automatic.phase,
          'Stable gain':rx.automatic.stable_tenth_db/10+' dB','Target gain':rx.automatic.target_tenth_db/10+' dB',
          Trials:rx.automatic.trials,Reversions:rx.automatic.reversions,
          'Last interruption':rx.automatic.last_pause_ms?rx.automatic.last_pause_ms+' ms':null}}/>}
        <footer><button>Apply for this boot</button>
          {d.saved_gain!==undefined&&<button class="primary" value="save">Apply and save</button>}</footer>
      </fieldset></form>}
      {dsp?.shadow!==undefined&&rx?.shadow_enabled!==false&&<>
        <h2>Signal measurements</h2>
        {!shadow&&<p>Waiting for continuous samples.</p>}
        {shadow&&<><Rows values={{...(!rx?.automatic_enabled&&{'Recommended gain':shadow.recommended_tenth_db===null?null:shadow.recommended_tenth_db/10+' dB',
          'Latest decision':reason[shadow.reason], 'Raise / hold / lower':shadow.up+' / '+(shadow.intervals-shadow.up-shadow.down)+' / '+shadow.down}),
          'Estimated noise floor':shadow.noise_dbfs.toFixed(1)+' dBFS','Clipped pairs per million':shadow.clip_ppm.toFixed(1),
          'Loud windows':shadow.loud_windows,'Meter time per block':shadow.meter_us===null?null:shadow.meter_us+' µs'}}/>
          <h2>Message strength · last {shadow.seconds.toFixed(1)} s</h2>
          <Rows values={{'Low amplitude (≤ −25 dBFS)':shadow.weak,Moderate:shadow.medium,'Strong (≥ −3 dBFS)':shadow.strong}}/>
          <h2>Last complete minute</h2>
          <Rows values={{'Aircraft heard twice or more':shadow.aircraft_minute??null,'Low-margin DF17 messages':shadow.low_margin_minute??null}}/></>}
      </>}
      {dsp&&<Rows values={{...decoding,'Mode S frames':dsp.frames.toLocaleString(),
        'Decoded blocks':dsp.blocks.toLocaleString(),'Dropped blocks':dsp.dropped.toLocaleString(),
        'Peak queue depth':dsp.queue_peak,'Mean per block':dsp.mean_us===null?null:dsp.mean_us+' µs',
        'Peak per block':dsp.blocks?dsp.peak_us+' µs':null}}/>}
      {feed&&<Rows values={{...forwarding,Destination:feed.host?feed.host+':'+feed.port:null,
        'TCP attempts':feed.attempts,Connections:feed.connections,'Records sent':feed.sent.toLocaleString(),
        'Records lost':feed.lost.toLocaleString(),'Records queued':feed.queued,'Peak records queued':feed.peak}}/>}
      <Rows values={{'P4 revision':(d.revision/100).toFixed(2),'CPU frequency':d.cpu_mhz+' MHz','C5 firmware':d.c5,'Station MAC':d.mac,'Reset reason (IDF)':d.reset_reason,'ESP-IDF':d.idf,'Build date':d.build,'ELF SHA-256':d.elf_sha256}}/>
      <Rows values={{'Free internal memory':memory(d.heap_free),'Minimum free':memory(d.heap_min),'Largest block':memory(d.heap_largest),'Free PSRAM':memory(d.psram_free),'Total PSRAM':memory(d.psram_total),Flash:memory(d.flash)}}/></>:
      <><section><h2 class={offline.value||!d.ip?'':'ok'}>{offline.value?'Offline':d.ip?'WiFi connected':'Reconnecting…'}</h2><p>{d.ssid} · {d.ip??'No address'}</p></section>
      {h&&<Rows values={{Receiver:conditions[h.state],...(h.reason&&{'Affected service':causes[h.reason]}),
        'Last restart':h.last_restart_reason?causes[h.last_restart_reason]:null,
        'Last sample':age(h.sample_age_s),'Last decoded block':age(h.decode_age_s),'Last Beast send':age(h.send_age_s)}}/>}
      {live&&<Rows values={{...live,...decoding,...forwarding}}/>}
      <Rows values={{Signal:d.rssi===null?null:d.rssi+' dBm',Channel:d.channel,Uptime:d.uptime_s+' s','Free internal memory':memory(d.heap_free),Firmware:d.version+' · '+d.running,'Boot state':d.valid?'Confirmed':d.trial?'Trial':'Unknown'}}/></>}
  </main>;
}
render(<App/>,document.getElementById('app')!);
void poll();
