import type {Info} from '../api';
import type {wifiConcerns} from '../wifiHealth';
import {Icon} from './Icon';
import {Rows} from './Receiver';
import {symbols} from './SignalPath';

// Show recent conditions together. The caller omits them for old readings.
export function Concerns({list}:{list:ReturnType<typeof wifiConcerns>}){
  return list.length?<ul class="advice loud concerns">{list.map(c=><li key={c.text}><span class={c.tone}><Icon i={symbols[c.tone]}/></span>{c.text}</li>)}</ul>:null;
}
// Keep the two largest units of a duration.
function duration(s:number){
  return s<60?s+' s':s<3600?Math.floor(s/60)+' min':s<86400?Math.floor(s/3600)+' h '+Math.floor(s/60)%60+' min':Math.floor(s/86400)+' d '+Math.floor(s/3600)%24+' h';
}
// Round a measurement to one decimal without hiding a missing value.
function measured(n:number|null,unit:string){return n===null?null:Math.round(n*10)/10+unit}
// Translate the modem modes that the coprocessor reports.
const modes:Record<string,string>={none:'Off',min_modem:'Minimum',max_modem:'Maximum',unknown:'Unknown'};
// Name the disconnect codes that home networks usually cause.
const reasons:Record<number,string>={2:'Authentication expired',3:'Deauthenticated',4:'Inactivity',5:'Access point full',
  8:'Receiver left the network',15:'Password handshake timed out',200:'Access point signal lost',201:'Network not found',202:'Authentication failed',
  203:'Association failed',204:'Handshake timed out',205:'Connection failed',207:'Roaming',210:'No compatible security mode',211:'Security mode too weak',212:'Signal too weak'};
// Keep the numeric code for every reason, including unlisted ones.
function disconnect(d:Info){
  if(!d.station_disconnects)return d.station_disconnects===0?'None':null;
  // Zero means that the driver supplied no reason.
  const code=d.station_last_reason;
  return code?(reasons[code]?reasons[code]+' ('+code+')':'Code '+code):null;
}
// Describe the current modem mode and any difference from the requested mode.
function power(p:NonNullable<Info['wifi_power_save']>){
  if(p.effective===null)return null;
  return (modes[p.effective]??p.effective)+(p.effective===p.requested?'':', requested '+(modes[p.requested]??p.requested).toLowerCase());
}
// Summarize five minutes of link measurements. Gateway silence is not a fault.
export function WifiQuality({d}:{d:Info}){
  // Earlier samples and the modem report can be absent independently.
  const h=d.wifi_health,p=d.wifi_power_save;
  if(!h)return null;
  // Name only the modem requests that failed.
  const errors=p?([['read before',p.before_error],['set',p.set_error],['read after',p.read_error]] as const).filter(([,code])=>code):[];
  // Report a gateway that never replies as unknown quality.
  const silent=h.probes>0&&!h.replies;
  // Omit a measurement that has no value yet.
  const summary=!h.probes?['gateway not measured']:silent?['no gateway replies']:
    [h.latency_ms!==null&&measured(h.latency_ms,' ms latency'),h.loss_pct!==null&&measured(h.loss_pct,'% loss')].filter(Boolean);
  return <details><summary>Connection quality <small>Last 5 minutes: {[...summary,h.disconnects_5m&&'disconnects '+h.disconnects_5m].filter(Boolean).join(', ')}</small></summary>
    {silent&&<p>Some gateways ignore ping, so latency and loss are unknown.</p>}
    <Rows values={{'Gateway ping replies':h.probes?h.replies+' of '+h.probes:null,'Gateway latency':measured(h.latency_ms,' ms'),'Latency variation':measured(h.jitter_ms,' ms'),
      'Ping loss':measured(h.loss_pct,'%'),'Signal range':h.rssi_min===null||h.rssi_max===null?null:h.rssi_min+' to '+h.rssi_max+' dBm',Disconnects:h.disconnects_5m}}/>
    <h3>Current connection</h3>
    <Rows values={{'Connected for':h.connected_s===null?null:duration(h.connected_s),'Smoothed signal':measured(d.rssi_smoothed??null,' dBm'),'Access point':d.bssid??null,
      ...(p&&{'Wi-Fi power saving':power(p),'Power saving before connection':p.before===null?null:modes[p.before]??p.before}),
      ...(errors.length&&{'Power saving errors (IDF)':errors.map(([step,code])=>step+' '+code).join(', ')})}}/></details>;
}
// Explain access point changes separately from the quality of the current link.
export function Roaming({d}:{d:Info}){
  // Counts cover the time since the last restart.
  const r=d.roaming;
  if(!r)return null;
  return <details><summary>Roaming and disconnects <small>{r.active?'Checking access points':'Since restart: switches '+r.successes+', failed '+r.failures}</small></summary>
    <Rows values={{'Last disconnect':disconnect(d),'Access point switches':r.successes,'Failed switches':r.failures,'Access point scans':r.scans,
      ...(r.last_scan_uptime_s!==undefined&&{'Last scan':duration(Math.max(0,d.uptime_s-r.last_scan_uptime_s))+' ago',
        'Best alternative':r.candidate_bssid?r.candidate_bssid+(r.candidate_rssi===undefined?'':', '+r.candidate_rssi+' dBm'):'None found'}),
      ...(r.previous_bssid&&{'Last switch from':r.previous_bssid,'Last switch cause':r.reason==='critical'?'Very weak signal':r.reason?'Weak signal':null})}}/></details>;
}
// Show the time in the local queue. Socket acceptance does not prove delivery.
export function OutputDelay({feed}:{feed:NonNullable<Info['beast']>}){
  if(feed.peak_5m===undefined)return null;
  // A null maximum means that no record reached the socket.
  const delay=feed.delay_ms??null;
  return <details><summary>Output delay <small>Last 5 minutes: {delay===null?'no records sent':'maximum '+measured(delay,' ms')}{!!feed.expired_5m&&', expired '+feed.expired_5m.toLocaleString()}</small></summary>
    <p>Records expire after 1 second in the queue.</p>
    <Rows values={{'Maximum delay to socket':measured(delay,' ms'),'Peak records queued':feed.peak_5m,'Records expired':feed.expired_5m?.toLocaleString()??null,'Records queued now':feed.queued}}/></details>;
}
