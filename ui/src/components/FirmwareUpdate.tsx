import {signal} from '@preact/signals';
import {api,busy,device,notice,offline,type Info} from '../api';

// Keep Panda's upload progress visible across page changes.
const progress=signal<number|null>(null);
// Send the app as a raw binary, never as a multipart form.
function upload(file:File){
  return new Promise<void>((resolve,reject)=>{
    // XMLHttpRequest exposes upload progress in captive browsers.
    const x=new XMLHttpRequest();
    x.open('POST','/ota');x.setRequestHeader('OTA-Type','ota_fw');x.timeout=190000;
    x.upload.onprogress=e=>{if(e.lengthComputable)progress.value=Math.round(e.loaded*100/e.total)};
    x.onerror=x.ontimeout=()=>reject(Error('Upload interrupted. Check the running firmware.'));
    x.onload=()=>x.status===200?resolve():reject(Error(x.responseText));
    x.send(file);
  });
}
// Match the new slot and ELF identity before and after accepting a trial.
async function change(info:Info,file?:File){
  if(!file&&!confirm('Restore the previous firmware? You cannot switch back without uploading again.'))return;
  busy.value=true;notice.value='';
  try{
    // The ESP-IDF application ELF digest starts at offset 176.
    const sha=file?Array.from(new Uint8Array(await file.slice(176,208).arrayBuffer()),b=>b.toString(16).padStart(2,'0')).join(''):null;
    if(file){progress.value=0;await upload(file)}else await api('/api/ota/rollback','');
    progress.value=null;notice.value='Waiting for restart. Keep this page open.';
    // Stop before a pending trial expires.
    const end=Date.now()+175000;
    while(Date.now()<end){
      await new Promise(r=>setTimeout(r,2000));
      // Network loss is normal while the radio restarts.
      let next:Info;
      try{next=await api<Info>('/api/info')}catch{continue}
      if(next.running===info.running)continue;
      device.value=next;
      if(file){
        if(next.elf_sha256!==sha)throw Error('The running build differs from the upload. Check the file before retrying.');
        if(next.trial){
          // Recheck the slot and digest before retrying a rejected or lost confirmation.
          if(next.ready)try{await api('/api/ota/confirm',sha!)}catch{continue}
          continue;
        }
      }
      if(!next.valid||next.trial)throw Error('The receiver has not confirmed the firmware. Check the running slot.');
      device.value=next;notice.value='Running '+next.version+' on '+next.running+'.';return;
    }
    throw Error('Firmware change not confirmed. Check the running slot.');
  }catch(e){notice.value=String(e)}finally{progress.value=null;busy.value=false}
}
// Request one restart and verify the new boot rather than a network interruption.
async function restart(info:Info){
  if(busy.value||!confirm('Restart receiver? Reception and forwarding will stop during the restart.'))return;
  busy.value=true;notice.value='Waiting for restart.';
  try{
    // Reserve enough time for each bounded request before polling again.
    const end=Date.now()+60000;
    // Support captive browsers without AbortSignal.timeout.
    const controller=new AbortController();
    // Bound both response headers and any rejection body.
    const timer=setTimeout(()=>controller.abort(),5000);
    try{
      // A reset can close the socket before its reply. Never repeat the POST.
      const response=await fetch('/api/restart',{method:'POST',signal:controller.signal}).catch(()=>null);
      if(response&&!response.ok)throw Error(await response.text());
    }finally{clearTimeout(timer)}
    while(Date.now()+6000<=end){
      await new Promise(resolve=>setTimeout(resolve,1000));
      // The original server can still answer before the scheduled reset.
      let next:Info;
      try{next=await api<Info>('/api/info')}catch{continue}
      if(next.boot_id==null||next.boot_id===info.boot_id)continue;
      device.value=next;offline.value=false;notice.value='Receiver restarted.';return;
    }
    notice.value='Restart not confirmed. Check the receiver status.';
  }catch(e){notice.value=String(e)}finally{busy.value=false}
}
// Group the application upload and verified fallback controls.
export function FirmwareUpdate({info}:{info:Info}){
  // Preserve trial, WiFi and operation locks for both firmware actions.
  const locked=busy.value||offline.value||!info.valid||!info.ip;
  return <><section><h2>Installed firmware</h2><p>{info.version} · {info.running} · {info.build}</p>
    <p><a href={`https://github.com/bradsjm/esp32-p4-adsb/releases/download/v${encodeURIComponent(info.version)}/adsb-p4-source.tar.gz`}>Source code</a>
      {' · '}<a href="https://github.com/bradsjm/esp32-p4-adsb">Repository for unpublished builds</a></p>
    {!info.valid&&!info.trial&&<p>Firmware not confirmed.</p>}</section>
    <form onSubmit={e=>{e.preventDefault();
      // Require a nonempty file before starting the upload.
      const file=new FormData(e.currentTarget).get('image');if(file instanceof File&&file.size)void change(info,file)}}>
      <fieldset disabled={locked}>
        <label>Application image (.bin)<input name="image" required type="file" accept=".bin"/></label>
        <p>Use the OTA image for this board, not the USB installation image. Keep this page open until the receiver confirms the update.</p>
        <footer><button class="primary">Install firmware</button></footer>
        {progress.value!==null&&<progress aria-label="Upload" max={100} value={progress.value}/>}
      </fieldset>
    </form>
    {info.previous&&<section><h2>Previous firmware</h2><p>To return to {info.version}, upload it again.</p>
      <footer><button class="danger" disabled={locked} onClick={()=>change(info)}>Restore {info.previous}</button></footer></section>}
  </>;
}

// Keep the verified restart separate from installation and rollback.
export function Restart({info}:{info:Info}){
  return info.boot_id==null?null:<details class="panel"><summary>Restart receiver</summary>
    <button disabled={busy.value||offline.value||!!info.stage||info.trial} onClick={()=>restart(info)}>Restart</button></details>;
}
