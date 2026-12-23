import {useLayoutEffect,useRef,useState} from 'preact/hooks';
import {useSettings} from './Settings';
import {busy,offline,saveSettings,stageBand,type Info,type WifiBand} from '../api';
import {Rows} from './Receiver';
import {WifiSignal} from './WifiPicker';

// Use the same mode names in the selector and the confirmation.
const bands:Record<WifiBand,string>={auto:'Automatic',prefer_5:'Prefer 5 GHz',prefer_24:'Prefer 2.4 GHz',only_5:'5 GHz only',only_24:'2.4 GHz only'};
// State the rule or the consequence that the name of a mode omits.
function hint(band:WifiBand,hotspot:string){
  return band==='auto'?'Uses 5 GHz unless 2.4 GHz is more than 10 dB stronger.':
    band==='prefer_5'||band==='prefer_24'?'Tries the preferred band for 15 seconds, then either band.':
    'If this band is unavailable, the receiver stays offline and opens the '+hotspot+' hotspot.';
}
// Use the same choices on active and inactive stations.
const choices=Object.entries(bands).map(([mode,name])=><option key={mode} value={mode}>{name}</option>);
// Save a future band policy independently of any credentials.
export function SavedBand({band,locked}:{band:WifiBand;locked:boolean}){
  // No live band or pending proposal participates in this draft.
  const form=useSettings(band,true,locked);
  return <form onSubmit={e=>{
    e.preventDefault();
    void form.save(()=>saveSettings('/api/settings',{wifi_band:form.value},d=>d.wifi_band===form.value,false));
  }}><fieldset disabled={form.disabled}>
    <label>Wi-Fi band<select value={form.value} onChange={e=>form.edit(e.currentTarget.value as WifiBand)}>{choices}</select></label>
    {form.actions}
  </fieldset></form>;
}
// Change only the band. The receiver reuses the saved network and password.
export function BandForm({info,actual,locked}:{info:Info;actual:Info['band'];locked:boolean}){
  // Follow the saved mode until the user selects another one.
  const [draft,setDraft]=useState<WifiBand|null>(null);
  // Distinguish this request from other operations that lock the form.
  const [sending,setSending]=useState(false);
  // Return focus to the selector when Discard disappears.
  const select=useRef<HTMLSelectElement>(null);
  // Single-band radios do not report a mode.
  const saved=info.wifi_band;
  if(!saved)return null;
  // A mode saved by another client can match the draft.
  const band=draft??saved,changed=band!==saved;
  // Report the other band as a normal result of a preference, not as a fault.
  const preferred=saved==='prefer_5'?'5 GHz':saved==='prefer_24'?'2.4 GHz':null,fallback=!changed&&preferred&&actual&&actual!==preferred;
  return <form onSubmit={async e=>{
    e.preventDefault();
    if(!changed)return;
    // Keep the selection, because only a confirmation saves it.
    setSending(true);
    try{await stageBand(band)}finally{setSending(false)}
  }}><fieldset disabled={locked||busy.value||offline.value}>
    <label>Wi-Fi band<select ref={select} name="wifi_band" value={band} aria-describedby="band-hint" onChange={e=>setDraft(e.currentTarget.value as WifiBand)}>
      {choices}</select></label>
    <p id="band-hint">{hint(band,info.hotspot)}{fallback&&' Fallback in use: '+actual+'.'}</p>
    {changed&&<><p class="reconnect">Reconnecting can close this page. From {info.ssid}, open <a href={'http://'+info.hostname+'.local/'}>{info.hostname}.local</a> and confirm within three minutes, or the receiver restores the saved band.</p>
      <footer class="save"><button class="primary">{sending?'Reconnecting…':'Reconnect Wi-Fi'}</button>
        {!sending&&<button type="button" onClick={()=>{setDraft(null);select.current?.focus()}}>Discard</button>}
        <span role="status">{sending?'':'Unsaved changes'}</span></footer></>}
  </fieldset></form>;
}
// Compare the requested mode with the new link before the user keeps it.
export function PendingBand({info,band,confirm}:{info:Info;band:WifiBand;confirm:()=>void}){
  // The form that had focus is gone, so continue from the page heading.
  useLayoutEffect(()=>document.querySelector('h1')?.focus({preventScroll:true}),[]);
  // Confirmation requires a response over the new link.
  const joined=!!info.ip&&!offline.value,waiting=offline.value?null:'Connecting…';
  // Name the mode that returns without a confirmation.
  const restore=info.wifi_band?bands[info.wifi_band]:'the saved band';
  return <section><h2>Confirm Wi-Fi band</h2>
    <Rows values={{'Requested band':bands[band],'Connected band':joined?info.band?info.band+', channel '+info.channel:null:waiting,'Wi-Fi network':info.ssid,'IP address':joined?info.ip:waiting}}/>
    <div class="row"><span>Signal</span><WifiSignal rssi={joined?info.rssi:null} channel={null}/></div>
    <p role="status">{!joined&&<>From {info.ssid}, open <a href={'http://'+info.hostname+'.local/'}>{info.hostname}.local</a>. </>}Confirm within three minutes, or the receiver restores {restore}.</p>
    <footer class="save"><button class="primary" disabled={!joined||busy.value} onClick={confirm}>Confirm network</button></footer></section>;
}
