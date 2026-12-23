import {sendRate,type Info,type Reading} from '../api';
import {beastConcerns,wifiConcerns,type Concern} from '../wifiHealth';
import {Icon} from './Icon';
import {Rows,Stat,counts} from './Receiver';
import {State,stages,symbols} from './SignalPath';
import {levels,quality} from './WifiPicker';

// Both cards describe one reading at its own time.
type Props={reading:Reading;now:number;stale:boolean};
// Show the stage explanation and every recent condition together. Omit them for old readings.
function Concerns({help,tone,list}:{help?:string;tone:Concern['tone'];list:Concern[]}){
  // A concern can already supply the stage explanation.
  const all=help&&!list.some(c=>c.text===help)?[{tone,text:help},...list]:list;
  return all.length?<ul class="advice loud concerns">{all.map(c=><li key={c.text}><span class={c.tone}><Icon i={symbols[c.tone]}/></span>{c.text}</li>)}</ul>:null;
}
// Keep the two largest units of a duration.
function duration(s:number){
  return s<60?s+' s':s<3600?Math.floor(s/60)+' min':s<86400?Math.floor(s/3600)+' h '+Math.floor(s/60)%60+' min':Math.floor(s/86400)+' d '+Math.floor(s/3600)%24+' h';
}
// Round a measurement to one decimal without hiding a missing value.
function measured(n:number|null,unit=''){return n===null?null:Math.round(n*10)/10+unit}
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
// Lead with the current link. The window measurements cover five minutes of one connection.
export function WifiLink({reading,now,stale}:Props){
  // The network stage names the state of this link.
  const d=reading.info,h=d.wifi_health,stage=stages(reading,now)[2];
  // Separate a new connection without a result from a gateway that never replies.
  const pending=!!d.ip&&h?.probes===0,silent=!!h?.probes&&!h.replies;
  // Both gateway measurements use the same probes.
  function gateway(n:number|null|undefined,unit:string){return pending?{value:'…'}:{value:measured(n??null),unit}}
  return <section><div class="pair"><h2>{stale?'Last Wi-Fi reading':'Wi-Fi link'}</h2><State stage={stage} stale={stale}/></div>
    {!stale&&<Concerns help={stage.help} tone={stage.tone==='bad'?'bad':'warn'} list={wifiConcerns(d)}/>}
    <div class="stats"><Stat label="Signal" value={d.rssi} unit="dBm" note={d.rssi===null?undefined:quality(d.rssi).name}/>
      <Stat label="Gateway latency" {...gateway(h?.latency_ms,'ms')} note="Last 5 min"/>
      <Stat label="Ping loss" {...gateway(h?.loss_pct,'%')} note="Last 5 min"/></div>
    {silent&&<p>Some gateways ignore ping, so latency and loss are unknown.</p>}
    <Rows values={{'Signal range, last 5 min':h?.rssi_min==null||h.rssi_max===null?null:levels(h.rssi_min,h.rssi_max),
      'Wi-Fi network':d.ssid,Band:d.band?d.band+', channel '+d.channel:null,'IP address':d.ip}}/>
    <Connection d={d}/><Roaming d={d}/></section>;
}
// Keep the technical link readings in a disclosure.
function Connection({d}:{d:Info}){
  // The modem report can be absent independently.
  const h=d.wifi_health,p=d.wifi_power_save;
  if(!h)return null;
  // Name only the modem requests that failed.
  const errors=p?([['read before',p.before_error],['set',p.set_error],['read after',p.read_error]] as const).filter(([,code])=>code):[];
  return <details><summary>Connection details <small>{h.connected_s===null?'':'Connected for '+duration(h.connected_s)+'. '}Disconnects in last 5 min: {h.disconnects_5m}</small></summary>
    <Rows values={{'Gateway ping replies':h.probes?h.replies+' of '+h.probes:null,'Latency variation':measured(h.jitter_ms,' ms'),
      'Smoothed signal':measured(d.rssi_smoothed??null,' dBm'),'Access point':d.bssid??null,
      ...(p&&{'Wi-Fi power saving':power(p),'Power saving before connection':p.before===null?null:modes[p.before]??p.before}),
      ...(errors.length&&{'Power saving errors (IDF)':errors.map(([step,code])=>step+' '+code).join(', ')})}}/></details>;
}
// Explain access point changes separately from the quality of the current link.
function Roaming({d}:{d:Info}){
  // Counts cover the time since the last restart.
  const r=d.roaming;
  if(!r)return null;
  return <details><summary>Roaming and disconnects <small>{r.active?'Checking access points':'Since restart: switches '+r.successes+', failed '+r.failures+', disconnects '+(d.station_disconnects??0)}</small></summary>
    <Rows values={{'Last disconnect':disconnect(d),'Access point switches':r.successes,'Failed switches':r.failures,'Access point scans':r.scans,
      ...(r.last_scan_uptime_s!==undefined&&{'Last scan':duration(Math.max(0,d.uptime_s-r.last_scan_uptime_s))+' ago',
        'Best alternative':r.candidate_bssid?r.candidate_bssid+(r.candidate_rssi===undefined?'':', '+r.candidate_rssi+' dBm'):'None found'}),
      ...(r.previous_bssid&&{'Last switch from':r.previous_bssid,'Last switch cause':r.reason==='critical'?'Very weak signal':r.reason?'Weak signal':null})}}/></details>;
}
// Translate the boundary that closed the last Beast connection.
const exits:Record<string,string>={session:'Reception or output settings changed',lease:'Network connection changed',
  peer_closed:'Closed by the server',receive:'Receive error',send:'Send error',deadline:'Send timed out'};
// Name the cause, the socket error and the time of the last closed connection.
function exit(b:NonNullable<Info['beast']>,uptime:number){
  // Only an open first connection proves that none has closed. Older firmware reports no cause.
  if(!b.last_exit)return b.connections<=(b.connected?1:0)?'None':null;
  return (exits[b.last_exit]??b.last_exit)+(b.exit_errno?' (error '+b.exit_errno+')':'')+
    (b.exit_uptime_s===undefined?'':', '+duration(Math.max(0,uptime-b.exit_uptime_s))+' ago');
}
// Records leave the queue after one second. Leave room to show a longer send.
const EXPIRY=1000,SCALE=1250;
// Show the rate and delay up to the local socket. Socket acceptance does not prove delivery.
export function OutputNow({reading,now,stale}:Props){
  // The caller renders this card only when the output service reports.
  const d=reading.info,b=d.beast!,stage=stages(reading,now)[3],sent=sendRate(reading);
  // A null maximum means that no record reached the socket.
  const delay=b.delay_ms??null;
  // Keep the discard boundaries separate, because records without a connection are not a fault of the output queue.
  const lost:[number|undefined,string][]=[[b.lost_unavailable,'Not connected'],[b.lost_expired,'Expired'],[b.lost_overflow,'Queue full'],
    [b.lost_unsent,'Send failed'],[b.lost_retired,'Connection closed']];
  return <section><div class="pair"><h2>{stale?'Last output reading':'Output now'}</h2><State stage={stage} stale={stale}/></div>
    {!stale&&<Concerns help={stage.help} tone={stage.tone==='bad'?'bad':'warn'} list={beastConcerns(d)}/>}
    {b.enabled&&<><div class="stats"><Stat label="Records sent" value={sent?sent.rate.toFixed(1):'…'} unit={sent?'/s':undefined} note={sent?'Last '+sent.seconds.toFixed(0)+' s':undefined}/>
      <Stat label="Longest delay" value={delay?.toLocaleString()} unit="ms" note="Last 5 min"/>
      <Stat label="Expired" value={b.expired_5m?.toLocaleString()} note="Last 5 min"/></div>
      {delay!==null&&<><div class="gauge" aria-hidden="true"><i style={{width:Math.min(100,100*delay/SCALE)+'%'}}/><b style={{left:100*EXPIRY/SCALE+'%'}}/></div>
        <div class="pair ends"><small>Queued records expire after 1,000 ms</small><small>{delay>SCALE?'Beyond 1,250 ms scale':'Scale to 1,250 ms'}</small></div></>}</>}
    <details><summary>Records lost <small>{counts(lost.map(([n,name])=>[n,name.toLowerCase()]),b.lost?'Since restart: '+b.lost.toLocaleString():'None since restart')}</small></summary>
      <Rows values={{...Object.fromEntries(lost.map(([n,name])=>[name,n?.toLocaleString()??null])),Total:b.lost.toLocaleString()}}/></details>
    <details><summary>Connections and queue <small>Since restart: connections {b.connections.toLocaleString()}, attempts {b.attempts.toLocaleString()}</small></summary>
      <Rows values={{'Last disconnect':exit(b,d.uptime_s),'Records sent since restart':b.sent.toLocaleString(),'Records queued now':b.queued,
        'Peak queue, last 5 min':b.peak_5m??null,'Peak queue since restart':b.peak}}/></details></section>;
}
