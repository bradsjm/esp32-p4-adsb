import {useState} from 'preact/hooks';
import {api,busy,notice,offline,saveSettings,type Info} from '../api';
import {useSettings} from './Settings';
import {WifiPicker} from './WifiPicker';
import {PendingBand} from './WifiBand';
import {Concerns,OutputDelay} from './LinkHealth';
import type {beastConcerns} from '../wifiHealth';

// Restore the finish step from the radio when the browser changes origin.
export function SetupWizard({info,finish,paused}:{info:Info;finish:()=>void;paused?:boolean}){
  // Keep device inputs mounted while switching steps.
  const [wifi,setWifi]=useState(false);
  // Show the new URL before the browser loses the hotspot.
  const [host,setHost]=useState(info.hostname);
  // Device confirmation must arrive via the newly acquired address.
  async function confirm(){
    busy.value=true;
    try{
      await api('/api/settings',JSON.stringify({confirm:info.stage}));
      notice.value=info.wifi_band_pending?'Wi-Fi band saved.':'Network saved.';finish();
    }catch(e){notice.value=String(e)}finally{busy.value=false}
  }
  // Only initial setup needs a separate device-name step.
  const joining=wifi||info.configured;
  if(info.stage&&info.wifi_band_pending)return <PendingBand info={info} band={info.wifi_band_pending} confirm={confirm}/>;
  if(info.stage)return <section><h2>Finish setup</h2><p>{info.ssid} · {info.ip||'Waiting for an address…'}</p>
    <p>Confirm within three minutes to keep these settings.</p>
    <button class="primary" disabled={!info.ip||busy.value} onClick={confirm}>Confirm network</button></section>;
  if(info.transport==='ethernet')return <EthernetIdentity info={info} locked={!!paused||info.trial}/>;
  return <form onSubmit={async e=>{
    e.preventDefault();
    if(!joining){setWifi(true);return}
    // Send a complete candidate. Do not save secrets in browser storage.
    const data=Object.fromEntries(new FormData(e.currentTarget));
    busy.value=true;
    try{
      await api('/api/settings',JSON.stringify(data));
      notice.value='Join '+data.ssid+' and open http://'+host+'.local/ to confirm within three minutes.';
    }catch(e){notice.value=String(e)}finally{busy.value=false}
  }}><fieldset disabled={paused||busy.value||offline.value||info.trial}>
    <div hidden={wifi}>{!info.configured&&<h2>Device</h2>}
      <label>Device name<input name="name" required maxLength={31} defaultValue={info.name}/></label>
      <label>Hostname<input name="hostname" required pattern="[a-zA-Z0-9]([a-zA-Z0-9\-]*[a-zA-Z0-9])?" maxLength={31} value={host} onInput={e=>setHost(e.currentTarget.value)}/></label>
    </div>
    {joining&&<>{!info.configured&&<h2>Wi-Fi</h2>}<WifiPicker initial={info.ssid} mode={info.wifi_band}/>
      <p>The connection may close. Join the selected network and open <a href={'http://'+host+'.local/'}>{host}.local</a> within three minutes. If the receiver cannot connect, rejoin {info.hotspot} after 30 seconds.</p></>}
    <footer>{wifi&&<button type="button" onClick={()=>setWifi(false)}>Back</button>}<button class="primary">{joining?'Connect':'Next'}</button></footer>
  </fieldset></form>;
}

// Save the device label and hostname over Ethernet in one request.
export function EthernetIdentity({info,locked}:{info:Info;locked:boolean}){
  // Edit the persisted values. The active hostname changes only on restart.
  const current={name:info.name,hostname:info.saved_hostname};
  const form=useSettings(current,true,locked);
  const v=form.value;
  return <form onSubmit={e=>{e.preventDefault();
    void form.save(()=>saveSettings('/api/settings',{name:v.name,hostname:v.hostname},
      d=>d.name===v.name&&d.saved_hostname===v.hostname,false));
  }}><fieldset disabled={form.disabled}>
    <label>Device name<input required maxLength={31} value={v.name} onInput={e=>form.edit({...v,name:e.currentTarget.value})}/></label>
    <label>Hostname<input required pattern="[a-zA-Z0-9]([a-zA-Z0-9\-]*[a-zA-Z0-9])?" maxLength={31} value={v.hostname} onInput={e=>form.edit({...v,hostname:e.currentTarget.value})}/></label>
    {info.saved_hostname!==info.hostname&&<p>The saved hostname applies after restart.</p>}
    {form.actions}
  </fieldset></form>;
}

// Save output permission and the destination together, independently of WiFi.
export function Beast({feed,concerns,locked}:{feed:NonNullable<Info['beast']>;concerns:ReturnType<typeof beastConcerns>;locked:boolean}){
  // Compare the entire destination including permission to forward.
  const current={host:feed.host,port:String(feed.port),enabled:feed.enabled};
  // Keep edits to the port as text until native numeric validation passes.
  const form=useSettings(current,feed.saved?.host===feed.host&&feed.saved.port===feed.port&&feed.saved.enabled===feed.enabled,
    locked||!feed.available);
  // Preserve incomplete input across polls and route changes.
  const v=form.value;
  // Identify connection issues separately from configuration errors.
  const status=!feed.available?'Unavailable':feed.enabled&&!feed.connected?'Connecting':null;
  // Match the firmware's canonical IPv4 and unicast address requirements.
  const [checked,check]=useState(false);
  // Empty addresses are valid only when output is off.
  const octets=v.host.trim().split('.'),first=Number(octets[0]);
  // Do not truncate pasted addresses to a different, valid endpoint.
  const valid=!v.host.trim()?!v.enabled:octets.length===4&&first>0&&first!==127&&first<224&&
    octets.every(n=>/^(0|[1-9][0-9]{0,2})$/.test(n)&&Number(n)<=255);
  return <form onSubmit={e=>{
    e.preventDefault();
    if(!valid){check(true);e.currentTarget.querySelector('input')?.focus();return}
    // An empty host clears a destination only while output is off.
    const host=v.host.trim(),port=Number(v.port),enabled=v.enabled;
    void form.save(()=>saveSettings('/api/beast',{host,port,enabled},d=>{
      // The live socket may still be connecting.
      const b=d.beast;
      return b?.host===host&&b.port===port&&b.enabled===enabled&&b.saved?.host===host&&b.saved.port===port&&b.saved.enabled===enabled;
    }));
  }}><fieldset disabled={form.disabled}>
    <div class="pair"><h2>Beast output</h2>{status&&<span>{status}</span>}</div>
    <Concerns list={concerns}/>
    <div class="fields"><label>Server IPv4 address<input name="host" inputMode="decimal" aria-invalid={checked&&!valid} aria-describedby={checked&&!valid?'host-error':undefined} onBlur={()=>check(true)}
      value={v.host} onInput={e=>form.edit({...v,host:e.currentTarget.value.trim()})}/>
      {checked&&!valid&&<small id="host-error" role="alert">Enter the server's IPv4 address without leading zeros.</small>}</label>
      <label>TCP port<input name="port" type="number" min={1} max={65535} required value={v.port}
        onInput={e=>{
          // Compare valid numeric ports with the canonical value returned by the receiver.
          const field=e.currentTarget;
          form.edit({...v,port:field.validity.valid?String(field.valueAsNumber):field.value});
        }}/></label></div>
    <label class="option">Forward messages<input type="checkbox" role="switch" checked={v.enabled} onChange={e=>form.edit({...v,enabled:e.currentTarget.checked})}/></label>
    {form.actions}
    <OutputDelay feed={feed}/>
  </fieldset></form>;
}
