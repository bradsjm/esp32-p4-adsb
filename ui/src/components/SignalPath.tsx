import {SEND_HOLD,sendRate,type Info,type Reading} from '../api';
import {beastConcerns,wifiConcerns} from '../wifiHealth';
import {check,circle,cpu,fault as faultIcon,radio,send,warn,wifi} from '../icons';
import {Icon} from './Icon';
import {db} from './Receiver';

// Pair each tone with a symbol and a state word, so color is never the only signal.
type Tone='ok'|'warn'|'bad'|'off';
// Draw one distinct symbol per tone.
export const symbols:Record<Tone,string>={ok:check,warn,bad:faultIcon,off:circle};
// Describe one stage between the antenna and the server.
type Stage={
  // Link the stage to the page that controls or explains it.
  name:string;to:string;icon:string;
  // Lead with the state and keep its measurements separate.
  state:string;tone:Tone;detail:string|null;
  // Explain the effect and the next action for an abnormal state.
  help?:string;
};
// Describe one abnormal condition and the page that resolves it.
type Fault={text:string;to:string;help:string;
  // Index the stage that shows this fault. Other faults need a separate notice.
  stage?:number};
// Describe each service fault by its effect and the next action.
const faults:Record<string,Fault>={
  acquisition:{stage:0,text:'USB capture fault',to:'receiver',help:'Reception stopped. Check the RTL-SDR cable and power.'},
  usb_disabled:{stage:0,text:'USB disabled',to:'receiver',help:'Reception is off. Check the RTL-SDR cable and power, then restart the receiver.'},
  unsupported:{stage:0,text:'Unsupported RTL-SDR',to:'receiver',help:'No supported profile matches this dongle. Attach a supported RTL-SDR.'},
  decoder:{stage:1,text:'Decoder fault',to:'diagnostics',help:'Messages are not decoded. Check Diagnostics.'},
  sender:{stage:3,text:'Beast sender fault',to:'network',help:'Messages are not forwarded. Check the server address, port and firewall.'},
  network:{stage:2,text:'Network fault',to:'network',help:'The network service stopped responding. Check the network settings.'},
  http:{text:'Web service fault',to:'diagnostics',help:'The web service stopped responding. Check Diagnostics.'}
};
// Read only the current service state. Counters and earlier restarts are not faults.
export function currentFault({health:h}:Info):Fault|null{
  if(h?.state==='recovery')return {text:'Recovery mode',to:'diagnostics',help:'Reception and forwarding are off. Check Diagnostics.'};
  if(h?.state!=='degraded'&&h?.state!=='recovering')return null;
  // Name an unlisted service instead of hiding its fault.
  return faults[h.reason??'']??{text:h.state==='degraded'?'Service fault':'Recovering',to:'diagnostics',help:'Check Diagnostics'+(h.reason?' for '+h.reason:'')+'.'};
}
// Describe USB hardware and capture before any decoding.
function radioStage(d:Info):Stage{
  // Keep the measured rate and the confirmed gain together.
  const rx=d.receiver,base={name:'Radio',to:'receiver',icon:radio};
  // Measurements apply only while samples arrive.
  const detail=rx.state==='streaming'?(rx.measured_sps/1e6).toFixed(2)+' MS/s, '+(rx.gain_tenth_db===null?'gain adjusting':db(rx.gain_tenth_db)):null;
  if(rx.state==='unsupported')return {...base,state:'Unsupported',tone:'bad',detail,help:faults.unsupported.help};
  if(rx.state==='disabled')return {...base,state:'Off',tone:'off',detail};
  if(!rx.present)return {...base,state:'Not detected',tone:'warn',detail,help:'No reception. Check the RTL-SDR cable and power.'};
  if(rx.state==='retrying')return {...base,state:'Retrying',tone:'warn',detail,help:faults.acquisition.help};
  if(rx.state==='streaming')return {...base,state:'Streaming',tone:'ok',detail};
  return {...base,state:{starting:'Starting',stopping:'Stopping',paused:'Paused',waiting:'Waiting'}[rx.state],tone:'off',detail};
}
// Describe decoding without inferring a fault from quiet traffic.
function decoderStage(d:Info):Stage{
  // One block spans 8192 pairs at 2.4 million pairs per second.
  const dsp=d.receiver.decoder,base={name:'Decoder',to:'decoder',icon:cpu};
  if(!dsp.available)return {...base,state:'Unavailable',tone:'bad',detail:null,help:faults.decoder.help};
  if(!dsp.active)return {...base,state:'Waiting for samples',tone:'off',detail:null};
  return {...base,state:'Decoding',tone:'ok',detail:dsp.mean_us===null?null:(dsp.mean_us*100/3413.33).toFixed(0)+'% of block time'};
}
// Separate a missing link from a link without an address.
function networkStage(d:Info):Stage{
  // Ethernet has no network name.
  const wired=d.transport==='ethernet',base={name:wired?'Ethernet':'Wi-Fi',to:'network',icon:wifi};
  if(d.ip)return {...base,state:'Connected',tone:'ok',detail:wired?d.ip:[d.ssid,d.rssi===null?null:d.rssi+' dBm',d.band].filter(Boolean).join(', ')};
  if(d.link)return {...base,state:'Waiting for address',tone:'warn',detail:wired?null:d.ssid,help:wired&&d.ethernet?.active_fixed?'Messages are not forwarded. Check the fixed Ethernet address.':'Messages are not forwarded. Check the DHCP server.'};
  return {...base,state:wired?'No cable':'Not connected',tone:'warn',detail:wired?null:d.ssid,
    help:wired?'Messages are not forwarded. Check the network cable.':'Messages are not forwarded. Check the Wi-Fi network and signal.'};
}
// Describe TCP forwarding. An open connection does not prove delivery to a map.
function beastStage(r:Reading,now:number):Stage{
  // Keep an unreported service separate from output that is off.
  const d=r.info,b=d.beast,base={name:'Beast output',to:'network',icon:send};
  if(!b)return {...base,state:'Not reported',tone:'off',detail:null};
  // The destination is empty until the user configures it.
  const detail=b.host?b.host+':'+b.port:null;
  if(!b.available)return {...base,state:'Unavailable',tone:'bad',detail,help:'Messages are not forwarded. Check Diagnostics.'};
  if(!b.enabled)return {...base,state:'Off',tone:'off',detail};
  if(b.connected){
    // Omit the rate until the first average is complete.
    const sent=sendRate(r);
    return {...base,state:sentRecently(r,now)?'Sent in last 10 s':'Connected',tone:'ok',detail:(sent?sent.rate.toFixed(0)+' records/s, ':'')+detail};
  }
  if(!d.ip)return {...base,state:'Waiting for network',tone:'off',detail};
  if(!d.receiver.decoder.active)return {...base,state:'Waiting for samples',tone:'off',detail};
  return {...base,state:'Connecting',tone:'warn',detail,help:'Messages are not reaching the server. Check its address, port and firewall.'};
}
// Report whether this session sent records recently, measured at the displayed time.
function sentRecently(r:Reading,now:number){return r.lastSendAt!==null&&now-r.lastSendAt<=SEND_HOLD}
// Order the stages as messages travel through the receiver.
export function stages(r:Reading,now:number):Stage[]{
  // Attach a current service fault to the stage that owns it.
  const d=r.info,problem=currentFault(d);
  return [radioStage(d),decoderStage(d),networkStage(d),beastStage(r,now)].map((stage,i)=>{
    if(problem?.stage===i&&stage.tone!=='bad')return {...stage,state:stage.tone==='ok'?'Fault':stage.state,tone:'bad',help:problem.help};
    // A working connection can still lose or delay records. The Network page lists every concern.
    const concern=stage.tone!=='ok'?undefined:i===2?wifiConcerns(d)[0]:i===3?beastConcerns(d)[0]:undefined;
    return concern?{...stage,state:concern.state,tone:concern.tone,help:concern.text}:stage;
  });
}
// Show a state with its symbol. Old readings lose their color.
export function State({stage,stale}:{stage:Stage;stale:boolean}){
  // Keep the state word, because the page also shows the reading age.
  const tone=stale?'off':stage.tone;
  return <strong class={'state '+tone}><Icon i={symbols[tone]}/>{stage.state}</strong>;
}
// Summarize the receiver in one line. Conditions that invalidate later ones come first.
export function summarize(shown:Reading,live:Reading,now:number,flags:{operation:string|null;offline:boolean;paused:boolean}):{text:string;tone:Tone;to?:string}{
  // Judge current faults from the live reading, even while the display is paused.
  const delayed=now-live.receivedAt>STALE,problem=delayed?null:currentFault(live.info);
  if(flags.operation)return {text:flags.operation,tone:'off'};
  if(flags.offline)return {text:'Connection lost',tone:'bad'};
  if(problem)return {text:problem.text,tone:'bad',to:problem.to};
  if(flags.paused)return {text:'Readings paused',tone:'off'};
  if(delayed)return {text:'Readings delayed',tone:'warn'};
  // Report the first stage that prevents reception.
  const [rf,dsp,,beast]=stages(shown,now),rx=shown.info.receiver,traffic=rx.decoder.traffic;
  if(shown.info.health?.state==='starting'||rx.state==='starting')return {text:'Starting',tone:'off'};
  if(rf.tone!=='ok')return {text:'Radio: '+rf.state.toLowerCase(),tone:rf.tone,to:rf.to};
  if(dsp.tone!=='ok')return {text:dsp.tone==='bad'?'Decoder unavailable':dsp.state,tone:dsp.tone,to:dsp.to};
  // Forwarding matters only after messages can arrive.
  const output='. Beast output: '+beast.state.toLowerCase(),tone=beast.tone==='ok'||beast.tone==='off'?'ok':beast.tone;
  if(!rx.shadow_enabled)return {text:'Decoding, live rates off'+output,tone,to:'receiver'};
  if(!traffic)return {text:'Measuring message rates'+output,tone:tone==='ok'?'off':tone};
  if(!traffic.messages_s)return {text:'No messages in '+traffic.seconds.toFixed(0)+' s'+output,tone:tone==='ok'?'off':tone};
  return {text:'Receiving'+output,tone,to:tone==='ok'?undefined:beast.to};
}
// Treat readings older than five missed polls as past.
export const STALE=5000;
// Format the age of a reading without claiming subsecond precision.
export function ago(ms:number){
  // A corrected browser clock can put the receipt time in the future.
  const s=Math.max(0,Math.floor(ms/1000));
  return s<60?s+' s ago':Math.floor(s/60)+' min ago';
}
// Show each stage with its link, state and measurements.
export function SignalPath({reading,now,stale}:{reading:Reading;now:number;stale:boolean}){
  return <section class="path"><h2>{stale?'Signal path, last reading':'Signal path'}</h2>
    <ol>{stages(reading,now).map(s=><li key={s.name}>
      <a href={'#/'+s.to}><Icon i={s.icon}/><span>{s.name}</span></a>
      <State stage={s} stale={stale}/>
      {s.detail&&<small>{s.detail}</small>}
      {!stale&&s.help&&<p>{s.help}</p>}</li>)}</ol>
  </section>;
}
