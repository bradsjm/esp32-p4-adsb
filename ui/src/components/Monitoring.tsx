import {useRef,useState} from 'preact/hooks';
import {saveMetrics,type Info} from '../api';
import {useSettings} from './Settings';

// Give the address without mDNS, because Prometheus containers often cannot resolve .local names.
function Endpoint({ip}:{ip:string}){
  // Build the URL from the station or Ethernet address, not from the browser location.
  const url='http://'+ip+'/metrics';
  // Report the result of the last copy until focus leaves the button.
  const [result,setResult]=useState<''|'copied'|'failed'>('');
  // Select the text here when the browser blocks clipboard access.
  const field=useRef<HTMLInputElement>(null);
  // Return focus here after the selection fallback succeeds.
  const button=useRef<HTMLButtonElement>(null);
  // Browsers expose the Clipboard API only on HTTPS and localhost, so plain HTTP needs a selection.
  async function copy(){
    try{await navigator.clipboard.writeText(url);setResult('copied')}
    catch{
      // A failed copy leaves the URL selected for a manual copy.
      const input=field.current;
      if(!input)return;
      input.focus();
      input.setSelectionRange(0,url.length);
      // The selection command also works without a secure context.
      const copied=document.execCommand('copy');
      if(copied)button.current?.focus();
      setResult(copied?'copied':'failed');
    }
  }
  return <><div class="copy">
    <div class="pair"><label for="metrics-url">Endpoint URL</label>
      <small role="status" class={result==='copied'?'ok':undefined}>{result==='copied'?'Copied':result&&'URL selected. Copy it manually.'}</small></div>
    <input id="metrics-url" ref={field} readOnly value={url} aria-describedby="metrics-hint"/>
    <button ref={button} type="button" aria-label="Copy endpoint URL" onClick={()=>void copy()} onBlur={()=>setResult('')}>Copy</button>
  </div><p id="metrics-hint">Recommended scrape interval: 15 seconds. The URL changes with the receiver's IP address.</p></>;
}

// Save permission to serve metrics. Prometheus controls the scrape interval.
export function Monitoring({info,locked}:{info:Info;locked:boolean}){
  // The setup hotspot runs only while the station has no network.
  const ip=info.ap?null:info.ip;
  // The receiver reports only the saved value, so there is no separate live copy.
  const form=useSettings(info.metrics_enabled,true,locked||!ip);
  // Keep the submitted value fixed if another edit follows.
  const enabled=form.value;
  return <section><h2>Monitoring</h2>
    <form onSubmit={e=>{e.preventDefault();void form.save(()=>saveMetrics(enabled))}}>
      <fieldset disabled={form.disabled}>
        <label class="option">Prometheus endpoint<input type="checkbox" role="switch" checked={enabled} onChange={e=>form.edit(e.currentTarget.checked)}/></label>
      </fieldset>
      {ip?<Endpoint ip={ip}/>:<p>Connect the receiver to your network to change this setting.</p>}
      {form.actions}
    </form></section>;
}
