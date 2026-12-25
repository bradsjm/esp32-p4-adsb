import {signal} from '@preact/signals';
import {acceptInfo,api,busy,exclusive,notice,offline,type Info} from '../api';
import {Icon} from './Icon';
import {check,circle,fault} from '../icons';

// Keep Panda's upload progress visible across page changes.
const progress=signal<number|null>(null);
// Describe one restart, installation or restore across page changes and reboots.
type Operation={
  // Name the operation in the page header.
  label:string;
  // List the observable steps. A plain restart has none.
  steps:readonly string[];
  // Index the active step, or the step that failed.
  step:number;
  // Keep the failure with its step until the next operation.
  error:string|null;
};
// Publish the operation to every page.
export const operation=signal<Operation|null>(null);
// Move forward only. A retry cannot return to an earlier step.
function reach(name:string){
  // Only the running operation can advance.
  const o=operation.value;
  if(o)operation.value={...o,step:Math.max(o.step,o.steps.indexOf(name))};
}
// Name a build by version and date, if the receiver reports the date.
function build(version:string,date?:string|null){return version+(date?', built '+date:'')}
// Send the app as a raw binary, never as a multipart form.
function upload(file:File){
  return exclusive(()=>new Promise<void>((resolve,reject)=>{
    // XMLHttpRequest exposes upload progress in captive browsers.
    const x=new XMLHttpRequest();
    x.open('POST','/ota');x.setRequestHeader('OTA-Type','ota_fw');x.timeout=190000;
    x.upload.onprogress=e=>{if(e.lengthComputable)progress.value=Math.round(e.loaded*100/e.total)};
    x.onerror=x.ontimeout=()=>reject(Error('Upload interrupted. Check the running firmware.'));
    x.onload=()=>x.status===200?resolve():reject(Error(x.responseText));
    x.send(file);
  }));
}
// Match the new slot and ELF identity before and after accepting a trial.
async function change(info:Info,file?:File){
  if(!file&&!confirm('Restore previous firmware ('+build(info.previous!,info.previous_build)+')? To return to the running firmware, upload it again.'))return;
  busy.value=true;notice.value='';
  operation.value={label:file?'Updating firmware':'Restoring previous firmware',
    steps:file?['Upload','Restart','Verify','Confirm']:['Restart','Verify'],step:0,error:null};
  try{
    // The ESP-IDF application ELF digest starts at offset 176.
    const sha=file?Array.from(new Uint8Array(await file.slice(176,208).arrayBuffer()),b=>b.toString(16).padStart(2,'0')).join(''):null;
    if(file){progress.value=0;await upload(file)}else await api('/api/ota/rollback','');
    progress.value=null;reach('Restart');
    // Stop before a pending trial expires.
    const end=Date.now()+175000;
    while(Date.now()<end){
      await new Promise(r=>setTimeout(r,2000));
      // Network loss is normal while the radio restarts.
      let next:Info;
      try{next=await api<Info>('/api/info')}catch{continue}
      if(next.running===info.running)continue;
      acceptInfo(next);
      reach('Verify');
      if(file){
        if(next.elf_sha256!==sha)throw Error('The running build differs from the upload. Check the file before retrying.');
        if(next.trial){
          if(next.ready){
            reach('Confirm');
            // A rejected or lost reply is not a result. Recheck the slot and digest before another attempt.
            await api('/api/ota/confirm',sha!).catch(()=>null);
          }
          continue;
        }
      }
      if(!next.valid||next.trial)throw Error('The receiver has not confirmed the firmware. Check the running slot.');
      operation.value=null;notice.value='Running '+next.version+' on '+next.running+'.';return;
    }
    throw Error('Firmware change not confirmed. Check the running slot.');
  }catch(e){
    // Keep the failed step with its cause. The next operation clears both.
    const o=operation.value!,error=o.steps[o.step]+' failed. '+(e instanceof Error?e.message:String(e));
    operation.value={...o,error};notice.value=error;
  }finally{progress.value=null;busy.value=false}
}
// Request one restart and verify the new boot rather than a network interruption.
async function restart(info:Info){
  if(busy.value||!confirm('Restart receiver? Reception and forwarding will stop during the restart.'))return;
  busy.value=true;notice.value='';
  // Suppress background requests when this origin is no longer the expected destination.
  let reconnect=false;
  // Distinguish a lost reply from an accepted restart at timeout.
  let accepted=false;
  operation.value={label:'Restarting receiver',steps:[],step:0,error:null};
  try{
    accepted=await exclusive(async()=>{
      // Support captive browsers without AbortSignal.timeout.
      const controller=new AbortController();
      // Bound both response headers and any rejection body.
      const timer=setTimeout(()=>controller.abort(),5000);
      try{
        // A reset can close the socket before its reply. Never repeat the POST.
        const response=await fetch('/api/restart',{method:'POST',signal:controller.signal}).catch(()=>null);
        if(response&&!response.ok)throw Error(await response.text());
        return !!response;
      }finally{clearTimeout(timer)}
    });
    // The hotspot disappears on restart. A pending wired address also changes the destination.
    const manual=info.transport==='wifi'&&info.setup_override,eth=info.ethernet;
    if(manual||eth?.pending){
      reconnect=true;
      notice.value=(accepted?'Restart request accepted. ':'No response to the restart request. ')+
        (manual?'Reconnect to the selected network and open '+info.hostname+'.local.':
          eth?.dhcp?"Find the receiver in the router's DHCP leases.":'Open http://'+eth?.ip+'/');
      return;
    }
    // Start after the queued request. Reserve enough time for each bounded request before polling again.
    const end=Date.now()+60000;
    while(Date.now()+6000<=end){
      await new Promise(resolve=>setTimeout(resolve,1000));
      // The original server can still answer before the scheduled reset.
      let next:Info;
      try{next=await api<Info>('/api/info')}catch{continue}
      if(next.boot_id==null||next.boot_id===info.boot_id)continue;
      acceptInfo(next);notice.value='Receiver restarted.';return;
    }
    notice.value=(accepted?'Restart request accepted but restart not confirmed. ':'No response to the restart request. ')+(info.ethernet&&info.coprocessor_target?
      'Check which network the receiver selected at startup.':'Check the receiver status.');
  }catch(e){notice.value=String(e)}finally{operation.value=null;busy.value=reconnect}
}
// Group the application upload and verified fallback controls.
export function FirmwareUpdate({info}:{info:Info}){
  // Preserve trial, WiFi and operation locks for both firmware actions.
  const locked=busy.value||offline.value||!info.valid||!info.ip||!!info.ethernet?.pending;
  return <><div class="cols"><section><h2>Running firmware</h2><strong class="version">{info.version}</strong><p>{info.running}, built {info.build}</p>
    <p><a href={`https://github.com/bradsjm/esp32-p4-adsb/releases/download/v${encodeURIComponent(info.version)}/adsb-p4-source.tar.gz`}>Source code</a>
      {' · '}<a href="https://github.com/bradsjm/esp32-p4-adsb">Repository for unpublished builds</a></p>
    {!info.valid&&!info.trial&&<p>Firmware not confirmed.</p>}</section>
    {info.previous&&<section><h2>Previous firmware</h2><strong class="version">{info.previous}</strong>
      <p>Other slot{info.previous_build?', built '+info.previous_build:''}</p>
      <footer><button class="danger" disabled={locked} onClick={()=>change(info)}>Restore previous firmware</button></footer></section>}</div>
    {info.ethernet?.pending&&<p role="status">Restart to apply Ethernet settings before installing or restoring firmware.</p>}
    {info.ethernet&&info.coprocessor_target&&<p>Do not change the Ethernet connection during the update.</p>}
    {operation.value&&operation.value.steps.length>0&&<Steps {...operation.value}/>}
    <form onSubmit={e=>{e.preventDefault();
      // Require a nonempty file before starting the upload.
      const file=new FormData(e.currentTarget).get('image');if(file instanceof File&&file.size)void change(info,file)}}>
      <fieldset disabled={locked}>
        <label>Application image (.bin)<input name="image" required type="file" accept=".bin"/></label>
        <p>Use the OTA image for this board, not the USB installation image. Keep this page open until the receiver confirms the update.</p>
        <footer><button class="primary">Install firmware</button></footer>
      </fieldset>
    </form>
  </>;
}
// Show the observable stages of an update. Only the last stage proves success.
function Steps({label,steps,step,error}:Operation){
  return <section><h2>{label}</h2><ol class="steps">{steps.map((name,i)=>{
    // A failed step is no longer active.
    const active=i===step&&!error,failed=i===step&&!!error;
    return <li key={name} class={failed?'bad':i<step?'ok':active?'active':undefined} aria-current={active?'step':undefined}>
      <Icon i={failed?fault:i<step?check:circle}/><span>{name}<small>{failed?'Failed':i<step?'Done':active?'In progress':'Not started'}</small></span></li>;
  })}</ol>
  {progress.value!==null&&<progress aria-label="Upload" max={100} value={progress.value}/>}
  {error&&notice.value!==error&&<p class="bad">{error}</p>}</section>;
}

// Keep the verified restart separate from installation and rollback.
export function Restart({info}:{info:Info}){
  return info.boot_id==null?null:<details class="panel"><summary>Restart receiver</summary>
    <button disabled={busy.value||offline.value||!!info.stage||info.trial} onClick={()=>restart(info)}>Restart</button></details>;
}
