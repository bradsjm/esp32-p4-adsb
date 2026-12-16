import {useState} from 'preact/hooks';
import {api,busy,notice,type Info} from '../api';
import {WifiPicker} from './WifiPicker';

// Restore the finish step from the radio when the browser changes origin.
export function SetupWizard({info,finish}:{info:Info;finish:()=>void}){
  // Keep device inputs mounted while switching steps.
  const [wifi,setWifi]=useState(false);
  // Show the new URL before the browser loses the hotspot.
  const [host,setHost]=useState(info.hostname);
  // Device confirmation must arrive via the newly acquired address.
  async function confirm(){
    busy.value=true;
    try{
      await api('/api/settings',JSON.stringify({confirm:info.stage}));
      notice.value='Network saved.';finish();
    }catch(e){notice.value=String(e)}finally{busy.value=false}
  }
  if(info.stage)return <section><h2>Finish setup</h2><p>{info.ssid} · {info.ip||'Waiting for an address…'}</p>
    <p>Confirm within three minutes to keep these settings.</p>
    <button class="primary" disabled={!info.ip||busy.value} onClick={confirm}>Confirm network</button></section>;
  return <form onSubmit={async e=>{
    e.preventDefault();
    if(!wifi){setWifi(true);return}
    // Send a complete candidate. Do not save secrets in browser storage.
    const data=Object.fromEntries(new FormData(e.currentTarget));
    busy.value=true;
    try{
      await api('/api/settings',JSON.stringify(data));
      notice.value='Join '+data.ssid+' and open http://'+host+'.local/ to confirm within three minutes.';
    }catch(e){notice.value=String(e)}finally{busy.value=false}
  }}><fieldset disabled={busy.value||info.trial}>
    <div hidden={wifi}><h2>Device · 1 of 3</h2>
      <label>Device name<input name="name" required maxLength={31} defaultValue={info.name}/></label>
      <label>Hostname<input name="hostname" required pattern="[a-zA-Z0-9]([a-zA-Z0-9\-]*[a-zA-Z0-9])?" maxLength={31} value={host} onInput={e=>setHost(e.currentTarget.value)}/></label>
    </div>
    {wifi&&<><h2>WiFi · 2 of 3</h2><WifiPicker initial={info.ssid}/>
      <p>The connection may close. Join the selected network and open <a href={'http://'+host+'.local/'}>{host}.local</a> within three minutes. If the receiver cannot connect, rejoin {info.hotspot} after 30 seconds.</p></>}
    <footer>{wifi&&<button type="button" onClick={()=>setWifi(false)}>Back</button>}<button class="primary">{wifi?'Connect':'Next'}</button></footer>
  </fieldset></form>;
}
