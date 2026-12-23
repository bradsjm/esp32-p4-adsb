import {useState} from 'preact/hooks';
import {api,type WifiBand} from '../api';

// Panda scan rows with a manual SSID fallback for hidden networks.
type Network={ssid:string; channel:number; rssi:number; secure:boolean};
// Describe the observed band without pinning the radio to it.
function band(channel:number){return channel<=14?'2.4 GHz':'5 GHz'}
// Estimate link quality for display. These limits do not control the radio.
export function quality(rssi:number){
  return rssi>=-55?{bars:4,name:'Strong'}:rssi>=-67?{bars:3,name:'Good'}:rssi>=-75?{bars:2,name:'Fair'}:{bars:1,name:'Weak'};
}
// Name a signal range, or one level if it did not change.
export function levels(low:number,high:number){return (low===high?'':low+' to ')+high+' dBm'}
// Show the estimate with the measurement, channel and band that support it.
export function WifiSignal({rssi,channel}:{rssi:number|null;channel:number|null}){
  // Omit the bars without a measurement.
  const q=rssi===null?null:quality(rssi);
  return <span class="wifi">{q&&<span class="bars" aria-hidden="true">{[1,2,3,4].map(n=><i key={n} class={n<=q.bars?'on':undefined}/>)}</span>}
    <span>{q?q.name+', '+rssi+' dBm':'Signal unavailable'}{channel!==null&&<small>{band(channel)}, channel {channel}</small>}</span></span>;
}
// State how the saved band mode limits a new network. Single-band radios report no mode.
function rule(mode?:WifiBand){
  // Both limited modes and both preferences end with the band.
  const name=mode?.endsWith('_5')?'5 GHz':'2.4 GHz';
  return mode?.startsWith('only')?'The saved Wi-Fi band allows only '+name+'.':mode?.startsWith('prefer')?'The receiver tries '+name+' first.':'The radio chooses the band.';
}
// Preserve the typed SSID if a scan is empty or unavailable.
export function WifiPicker({initial,mode}:{initial:string;mode?:WifiBand}){
  // Current station name.
  const [ssid,setSsid]=useState(initial);
  // Scan results for the current form only.
  const [nets,setNets]=useState<Network[]>([]);
  // Describe empty scans separately from a radio error.
  const [status,setStatus]=useState('');
  // Avoid overlapping scans.
  const [scanning,setScanning]=useState(false);
  // Ask the manager for nearby access points.
  async function scan(){
    setScanning(true);setStatus('');
    try{
      // A limited band mode also limits this list. The rule below states the limit.
      const {networks}=await api<{networks:Network[]}>('/api/wifi/scan');
      setNets(networks);if(!networks.length)setStatus('No networks found. Enter the name or scan again.');
    }catch(e){setStatus(String(e))}finally{setScanning(false)}
  }
  return <><button type="button" disabled={scanning} onClick={scan}>{scanning?'Scanning…':'Scan for networks'}</button>
    {status&&<p role="status">{status}</p>}
    {nets.map(n=><button type="button" class="row" onClick={()=>setSsid(n.ssid)}><span>{n.ssid}{!n.secure&&<small>Open network</small>}</span><WifiSignal rssi={n.rssi} channel={n.channel}/></button>)}
    <p>Selecting a network saves its name. {rule(mode)}</p>
    <label>Wi-Fi network<input required name="ssid" maxLength={32} value={ssid} onInput={e=>setSsid(e.currentTarget.value)}/></label>
    <label>Wi-Fi password<input name="password" type="password" minLength={8} maxLength={63} autoComplete="off"/></label>
    <p>Leave the password blank for an open network.</p></>;
}
