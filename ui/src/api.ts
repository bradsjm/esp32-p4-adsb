import {signal} from '@preact/signals';

// Shape of GET /api/info. Nullable measurements are unavailable.
export interface Info {
  // Recovery omits SD history.
  history?:{state:string; first:number; last:number; invalid:number};
  // Identify restarts independently of the firmware version.
  boot_id?:number;
  // Count station disconnects separately from TCP retries.
  station_disconnects?:number;
  // Report supervisor state when the snapshot is available.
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
  // Null indicates an unknown startup state.
  saved_gain:{gain_tenth_db:number;shadow_enabled:boolean;automatic_enabled:boolean}|null;
  // Report the outbound Beast client when available.
  beast?:{
    // Keep startup permission bound to the saved address and port.
    saved:{host:string;port:number;enabled:boolean}|null;
    // Current destination and requested forwarding state.
    host:string; port:number; enabled:boolean;
    // Separate local availability from a live socket.
    available:boolean; connected:boolean;
    // Count records, connection attempts and queue occupancy since boot.
    sent:number; lost:number; attempts:number; connections:number; queued:number; peak:number;
  };
  // Report receiver state even when the radio is absent.
  receiver:{
    // List supported tuner steps in tenths of a decibel.
    gains_tenth_db:number[];
    // Separate the requested gain and monitoring mode from live readings.
    requested_tenth_db:number; shadow_enabled:boolean;
    // Distinguish the selected mode from hardware availability.
    automatic_enabled:boolean; automatic_available:boolean;
    // Report controller activity only while automatic mode is selected.
    automatic?:{
      // Report the active goal and the last automatic adjustment.
      target_tenth_db:number; last_reason:'hold'|'quiet'|'noisy'|'loud'|'severe';
      // Count confirmed steps in either direction since startup.
      increases:number; decreases:number; last_pause_ms:number;
    };
    // Include decoder statistics in the receiver snapshot.
    decoder:{
      // Track requested, saved and active settings.
      options:DecoderOptions;
      // Activity requires processed samples, not a validated frame.
      available:boolean; active:boolean;
      // Count work and messages since boot.
      blocks:number; dropped:number; queue_peak:number; frames:number; df17_18:number;
      // Wait for the first 256 blocks before reporting a mean.
      mean_us:number|null; peak_us:number;
      // Keep traffic across gain changes until a sample loss or a new stream.
      traffic?:{
        // Rate denominators exclude settling time.
        seconds:number; messages_s:number; positions_s:number;
        // Omit during startup and report null if the address table filled.
        aircraft_minute?:number|null;
      };
      // A gap invalidates the last estimate.
      shadow?:{
        // The recommendation never changes the actual tuner setting.
        recommended_tenth_db:number|null; reason:'hold'|'quiet'|'noisy'|'loud'|'severe';
        // Count decisions since samples became continuous.
        intervals:number; up:number; down:number;
        // Distinguish samples at converter limits from loud windows.
        noise_dbfs:number; clip_ppm:number; loud_windows:number; meter_us:number|null;
        // Count samples behind the two noise references. Earlier firmware omits these.
        noise_low?:number; noise_below_high?:number; noise_samples?:number;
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
  name:string; hostname:string; saved_hostname:string; ssid:string; hotspot:string; ap:boolean;
  transport:'wifi'|'ethernet'; link:boolean;
  configured:boolean; stage:number; ip:string|null; error:string|null;
  coprocessor_target:string|null; coprocessor_version:string|null;
  // Identify the current access point independently of the receiver MAC.
  bssid?:string|null; band?:'2.4 GHz'|'5 GHz'|null;
  // Filtered link signal and automatic handovers since boot.
  rssi_smoothed?:number|null;
  roaming?:{
    // Count automatic attempts separately from ordinary network changes.
    active:boolean; scans:number; successes:number; failures:number;
    // Report the last scan even if it found no alternative.
    last_scan_uptime_s?:number; candidate_bssid:string|null; candidate_rssi?:number;
    // Identify the source and trigger of the last handover attempt.
    previous_bssid:string|null; reason?:'weak'|'critical';
  };
  channel:number|null; rssi:number|null; uptime_s:number;
  heap_free:number; heap_min:number; heap_largest:number; psram_free:number; psram_total:number;
  revision:number; cpu_mhz:number; reset_reason:number; flash:number|null; mac:string|null;
  // Describe the last stored panic, which can predate this boot and this build.
  last_crash?:{
    // Identify the build that crashed and the reset it caused.
    elf_sha256:string; reset_reason:number; first_core:number; persisted:boolean;
    // List program counters for each core that supplied a trace.
    core0?:string[]; core1?:string[];
  }|null;
  version:string; build:string; idf:string; running:string; previous:string|null;
  // Date the inactive build. Earlier firmware omits this field.
  previous_build?:string|null;
  trial:boolean; ready:boolean; valid:boolean; elf_sha256:string;
}
// Keep one traffic observation, or null where the line must break.
type TrendPoint={at:number;rate:number|null};
// Bind a snapshot to the browser time and to the facts derived from earlier snapshots.
export type Reading={
  // Keep the wire format separate from browser observations.
  info:Info;
  // Record the browser receipt time in milliseconds.
  receivedAt:number;
  // Record the last observed increase of sent records in this Beast session.
  lastSendAt:number|null;
  // Retain up to two minutes of message rates from one continuous stream.
  trend:readonly TrendPoint[];
};
// Break comparisons when more than two ordinary polls are missing.
const POLL_GAP=3000;
// Bound the trend to the time an antenna adjustment needs.
export const TREND_SPAN=120000;
// Show a send observation long enough to bridge sparse traffic.
export const SEND_HOLD=10000;
// Identify one live Beast connection, or null while no connection is usable.
function session({boot_id,beast:b}:Info){
  return boot_id!=null&&b?.enabled&&b.available&&b.connected?[boot_id,b.host,b.port,b.connections].join():null;
}
// Identify one uninterrupted rate window. The firmware restarts the window when any part changes.
function stream({boot_id,receiver:rx}:Info){
  return rx.state==='streaming'&&rx.decoder.active?[boot_id,rx.streams,rx.shadow_enabled,rx.gaps,rx.decoder.dropped].join():null;
}
// Derive forwarding activity from two snapshots of the same Beast session.
function lastSend(prev:Reading,next:Info,at:number,continuous:boolean):number|null{
  // Compare the connection before its counter.
  const id=session(next);
  if(!id||id!==session(prev.info))return null;
  // A connected session always includes the counter.
  const added=next.beast!.sent-prev.info.beast!.sent;
  if(added<0)return null;
  if(continuous&&added)return at;
  return prev.lastSendAt!==null&&at-prev.lastSendAt<=SEND_HOLD?prev.lastSendAt:null;
}
// Extend the message rate series without joining unrelated streams.
function extend(prev:Reading|null,next:Info,at:number,continuous:boolean):readonly TrendPoint[]{
  // Stopped reception has no stream to extend.
  const id=stream(next);
  if(!id)return [];
  // Drop observations that left the visible window. Start again after a clock correction.
  const points=prev&&at>=prev.receivedAt&&stream(prev.info)===id?prev.trend.filter(p=>p.at>=at-TREND_SPAN):[];
  // Use null for a snapshot without a completed rate window.
  const rate=next.receiver.decoder.traffic?.messages_s??null;
  if(points.length&&points[points.length-1].rate!==null&&(!continuous||rate===null))points.push({at,rate:null});
  if(rate!==null)points.push({at,rate});
  return points;
}
// Combine a new snapshot with the preceding reading. This function has no side effects.
function advance(prev:Reading|null,next:Info,at:number,outage:boolean):Reading{
  // Measure the receipt gap. A corrected browser clock can make it negative.
  const gap=prev?at-prev.receivedAt:0;
  // Compare counters only between uninterrupted polls.
  const continuous=!outage&&gap>=0&&gap<=POLL_GAP;
  return {info:next,receivedAt:at,lastSendAt:prev&&gap>=0?lastSend(prev,next,at,continuous):null,trend:extend(prev,next,at,continuous)};
}
// Preserve the last reading during a network transition.
export const device=signal<Reading|null>(null);
// Signal a lost connection independently of the last reported IP.
export const offline=signal(false);
// Suspend ordinary polling while uploading or switching networks.
export const busy=signal(false);
// Keep the result visible when the user changes views.
export const notice=signal('');
// Accept one verified response. Only this function writes the current reading.
export function acceptInfo(next:Info){
  device.value=advance(device.value,next,Date.now(),offline.value);
  offline.value=false;
}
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
// Invalidate replies started before a write, even if they finish after its readback.
let revision=0;
// Only one refresh can be in flight, including after the tab becomes visible.
export async function poll(){
  if(!document.hidden&&!busy.value){
    // A settings request can complete between this request and its response.
    const start=revision;
    try{
      // Check the busy flag again after awaiting a radio response.
      const next=await api<Info>('/api/info');
      if(!busy.value&&start===revision)acceptInfo(next);
    }catch{if(start===revision&&!busy.value)offline.value=true}
  }
  setTimeout(poll,1000);
}
// Count contributions separately from confirmed broadcasts.
type DecoderWindow={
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
// Save one complete configuration and verify both the request and its durable copy.
// The persist flag is optional because the Ethernet identity endpoint rejects it.
export async function saveSettings(path:string,settings:object,verified:(info:Info)=>boolean,persist=true){
  if(busy.value||offline.value)throw Error('Wait for the receiver and try again.');
  busy.value=true;
  revision++;
  notice.value='';
  try{
    await api(path,JSON.stringify(persist?{...settings,persist:true}:settings));
    // Worker activation may lag behind acceptance until samples arrive.
    const next=await api<Info>('/api/info');
    acceptInfo(next);
    if(!verified(next))throw Error('The receiver did not confirm these settings. Check the values and save again.');
  }finally{busy.value=false}
}
