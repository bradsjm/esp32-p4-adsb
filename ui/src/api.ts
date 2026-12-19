import {signal} from '@preact/signals';

// Shape of GET /api/info. Nullable measurements are unavailable.
export interface Info {
  // Older builds and recovery omit SD history.
  history?:{state:string; first:number; last:number; invalid:number};
  // Identify restarts independently of the firmware version.
  boot_id?:number;
  // Count station disconnects separately from TCP retries.
  station_disconnects?:number;
  // Older firmware omits the supervisor report.
  health?:{
    // Describe the local pipeline independently of WiFi availability.
    state:'starting'|'waiting'|'running'|'degraded'|'recovering'|'recovery';
    // Identify the affected service and previous restart cause.
    reason:string|null; last_restart_reason:string|null;
    // Count consecutive faults and restarts since power-up.
    failure_streak:number; automatic_restarts:number;
    // Leave unseen events blank.
    sample_age_s:number|null; decode_age_s:number|null; send_age_s:number|null;
  };
  // Missing fields identify older firmware. Null indicates an unknown startup state.
  saved_gain?:{gain_tenth_db:number;shadow_enabled:boolean;automatic_enabled:boolean}|null;
  // Older firmware has no outbound Beast client.
  beast?:{
    // Keep startup permission bound to the saved address and port.
    saved?:{host:string;port:number;enabled:boolean}|null;
    // Current destination and requested forwarding state.
    host:string; port:number; enabled:boolean;
    // Separate local availability from a live socket.
    available:boolean; connected:boolean;
    // Count records, connection attempts and queue occupancy since boot.
    sent:number; lost:number; attempts:number; connections:number; queued:number; peak:number;
  };
  // Management-only firmware has no receiver snapshot.
  receiver?:{
    // Boot-only control fields are absent on earlier firmware.
    // Earlier receivers only support the two initial trial settings.
    gains_tenth_db?:number[];
    requested_tenth_db?:number; shadow_enabled?:boolean;
    // The adaptive controller is absent on previous releases.
    automatic_enabled?:boolean; automatic_available?:boolean;
    // Report controller activity only while automatic mode is selected.
    automatic?:{
      // Compare the accepted gain with the current trial.
      phase:string; stable_tenth_db:number; target_tenth_db:number;
      // Count changes since enabling automatic mode.
      trials:number; reversions:number; last_pause_ms:number;
    };
    // Earlier firmware reports acquisition only.
    decoder?:{
      // Optional for devices running firmware without Advanced settings.
      options?:DecoderOptions;
      // Activity requires processed samples, not a validated frame.
      available:boolean; active:boolean;
      // Count work and messages since boot.
      blocks:number; dropped:number; queue_peak:number; frames:number; df17_18:number;
      // Wait for the first 256 blocks before reporting a mean.
      mean_us:number|null; peak_us:number;
      // Older builds omit shadow mode. A gap invalidates the last estimate.
      shadow?:{
        // The recommendation never changes the actual tuner setting.
        recommended_tenth_db:number|null; reason:'hold'|'quiet'|'noisy'|'loud'|'severe';
        // Count decisions since samples became continuous.
        intervals:number; up:number; down:number;
        // Distinguish samples at converter limits from loud windows.
        noise_dbfs:number; clip_ppm:number; loud_windows:number; meter_us:number|null;
        // Count repeat DF17 addresses when the full minute fits the address table.
        aircraft_minute?:number;
        // Count DF17 messages close to the local noise estimate over the last full minute.
        low_margin_minute?:number;
        // Partition frames over the same rolling period as both rates.
        seconds:number; weak:number; medium:number; strong:number; messages_s:number; positions_s:number;
      }|null;
    };
    // Identify the attachment without relying on a USB address.
    state:'waiting'|'starting'|'streaming'|'stopping'|'retrying'|'unsupported'|'paused'|'disabled';
    // Use null for readings that require an active tuner.
    present:boolean; profile:string|null; gain_tenth_db:number|null; last_error:number|null;
    // Distinguish the requested rate from measured delivery.
    frequency_hz:number; target_sps:number; measured_sps:number;
    // Count starts and losses since the last boot.
    streams:number; disconnects:number; retries:number; gaps:number;
    // Separate malformed input from driver faults.
    short_blocks:number; invalid_blocks:number; usb_errors:number; overruns:number;
  };
  name:string; hostname:string; ssid:string; hotspot:string; ap:boolean;
  configured:boolean; stage:number; ip:string|null; error:string|null;
  c5:string|null; channel:number|null; rssi:number|null; uptime_s:number;
  heap_free:number; heap_min:number; heap_largest:number; psram_free:number; psram_total:number;
  revision:number; cpu_mhz:number; reset_reason:number; flash:number|null; mac:string|null;
  version:string; build:string; idf:string; running:string; previous:string|null;
  trial:boolean; ready:boolean; valid:boolean; elf_sha256:string;
}
// Preserve the last snapshot during a network transition.
export const device=signal<Info|null>(null);
// Signal a lost connection independently of the last reported IP.
export const offline=signal(false);
// Suspend ordinary polling while uploading or switching networks.
export const busy=signal(false);
// Keep the result visible when the user changes views.
export const notice=signal('');
// Return the actual device error on a rejected change.
export async function api<T>(path:string,body?:string):Promise<T>{
  // Bound a request even in a captive browser without AbortSignal.timeout.
  const controller=new AbortController();
  // Allow a full WiFi scan.
  const timer=setTimeout(()=>controller.abort(),path.endsWith('scan')?25000:path==='/api/gain'?8000:5000);
  try{
    // Disable cached trial state.
    const response=await fetch(path,{method:body===undefined?'GET':'POST',body,cache:'no-store',signal:controller.signal});
    if(!response.ok)throw Error(await response.text());
    return await response.json();
  }finally{clearTimeout(timer)}
}
// Only one refresh can be in flight, including after the tab becomes visible.
export async function poll(){
  if(!document.hidden&&!busy.value){
    try{
      // Check the busy flag again after awaiting a radio response.
      const next=await api<Info>('/api/info');
      if(!busy.value){device.value=next;offline.value=false}
    }catch{offline.value=true}
  }
  setTimeout(poll,1000);
}
// Count contributions separately from confirmed broadcasts.
export type DecoderWindow={
  // Keep experimental candidates out of ordinary reception totals.
  stock_es:number;extra_es:number;experimental_es:number;
  // Index both arrays by the bit position in the option mask.
  counts:number[];es_counts:number[];
};
// A new generation begins with the first accepted block of a changed mask.
export type DecoderOptions={
  // The worker can lag behind a request while waiting for samples.
  requested:number;active:number;saved:number|null;
  // Report the measurement period independently of dashboard uptime.
  generation:number;elapsed_s:number;
  // Include the current partial minute in each rolling window.
  m15:DecoderWindow;h1:DecoderWindow;session:DecoderWindow;
};
// Verify the request now and show pending activation until the worker acknowledges it.
export async function setDecoder(mask:number,persist:boolean){
  if(busy.value)return false;
  busy.value=true;
  notice.value='';
  try{
    await api('/api/decoder',JSON.stringify({mask,persist}));
    // Polling resumes after the explicit readback.
    const next=await api<Info>('/api/info');
    device.value=next;
    // Keep failed proposals editable even when the live mask changed.
    const options=next.receiver?.decoder?.options;
    if(options?.requested!==mask||persist&&options.saved!==mask)
      throw Error('Could not verify decoder settings. Check the selection and try again.');
    return true;
  }catch(e){notice.value=String(e);return false}finally{busy.value=false}
}
// Check the requested gain separately from the first settled samples.
export async function setGain(gain:number,shadow:boolean,automatic=false,persist=false){
  if(busy.value)return;
  busy.value=true;
  notice.value='';
  try{
    await api('/api/gain',JSON.stringify({gain_tenth_db:gain,shadow_enabled:shadow,automatic_enabled:automatic||undefined,persist:persist||undefined}));
    // The radio may still be starting or unplugged.
    const next=await api<Info>('/api/info');
    device.value=next;
    if(next.receiver?.requested_tenth_db!==gain||next.receiver.shadow_enabled!==shadow||
       !!next.receiver.automatic_enabled!==automatic)
      throw Error('Could not verify the gain settings.');
    if(persist&&(next.saved_gain?.gain_tenth_db!==gain||next.saved_gain.shadow_enabled!==shadow||
       next.saved_gain.automatic_enabled!==automatic))throw Error('Could not verify the startup gain.');
    notice.value=persist?'Gain settings saved.':'Gain settings applied until restart.';
  }catch(e){notice.value=String(e)}finally{busy.value=false}
}
// Save forwarding independently of WiFi and verify the reported endpoint.
export async function saveBeast(host:string,port:number,enabled:boolean,persist?:boolean){
  if(busy.value)return;
  busy.value=true;
  notice.value='';
  try{
    await api('/api/beast',JSON.stringify({host,port,enabled,persist}));
    // Read the committed configuration before reporting success.
    const next=await api<Info>('/api/info');
    device.value=next;
    if(next.beast?.host!==host||next.beast.port!==port||next.beast.enabled!==enabled)
      throw Error('Could not verify the Beast settings.');
    if(persist&&(next.beast.saved?.host!==host||next.beast.saved.port!==port||next.beast.saved.enabled!==enabled))
      throw Error('Could not verify forwarding after restart.');
    notice.value=enabled?'Beast forwarding enabled.':'Beast forwarding off.';
  }catch(e){notice.value=String(e)}finally{busy.value=false}
}
