import {useState} from 'preact/hooks';
import {api} from '../api';

// Panda scan rows with a manual SSID fallback for hidden networks.
type Network={ssid:string; rssi:number; secure:boolean};
// Preserve the typed SSID if a scan is empty or unavailable.
export function WifiPicker({initial}:{initial:string}){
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
      // Only 5 GHz networks are eligible.
      const {networks}=await api<{networks:Network[]}>('/api/wifi/scan');
      setNets(networks);if(!networks.length)setStatus('No 5 GHz networks found. Enter the name or scan again.');
    }catch(e){setStatus(String(e))}finally{setScanning(false)}
  }
  return <><button type="button" disabled={scanning} onClick={scan}>{scanning?'Scanning…':'Scan for networks'}</button>
    {status&&<p role="status">{status}</p>}
    {nets.map(n=><button type="button" class="row" onClick={()=>setSsid(n.ssid)}>{n.ssid}<span>{n.secure?'':'Open · '}{n.rssi} dBm</span></button>)}
    <label>5 GHz network<input required name="ssid" maxLength={32} value={ssid} onInput={e=>setSsid(e.currentTarget.value)}/></label>
    <label>WiFi password<input name="password" type="password" minLength={8} maxLength={63} autoComplete="off"/></label>
    <p>Leave the password blank for an open network.</p></>;
}
