import {useEffect,useMemo,useRef,useState} from 'preact/hooks';
import {busy,offline,type Info} from '../api';

// Explain why the card stopped recording without hiding previously loaded rows.
const states:Record<string,string>={
  starting:'Preparing history. Recording starts after firmware confirmation.',
  recording:'Recording',
  memory:'Not enough memory to record history. Restart the receiver.',
  mount:'No readable SD card. Check the FAT32 card and restart the receiver.',
  space:'Recording stopped to keep 10% of the card free. Free up space and restart.',
  conflict:'ADSB.HST has a different format or is incomplete. Back it up and rename it before restarting.',
  read:'The receiver could not read history. Check the card and restart.',
  write:'Recording stopped because the card did not save the record. Check the card and restart.',
  limit:'The log reached its sequence limit. Archive ADSB.HST and restart with a new file.'
};
// Match the service codes in firmware/main/health.h.
const services=['','USB capture','Decoder','Beast sender','WiFi manager','HTTP service','USB disabled','Unsupported SDR','Manual'];

// Bound each request independently of the size of the export.
async function page(first:number,last:number){
  // Captive browsers may lack AbortSignal.timeout.
  const controller=new AbortController();
  // Never leave a download waiting on a disconnected receiver.
  const timer=setTimeout(()=>controller.abort(),5000);
  try{
    // Reject captive redirects and expired ranges instead of saving an incomplete export.
    const response=await fetch('/api/history.csv?first='+first+'&last='+last,{cache:'no-store',signal:controller.signal});
    if(!response.ok||!response.headers.get('content-type')?.startsWith('text/csv'))throw Error();
    return await response.text();
  }finally{clearTimeout(timer)}
}

// Read named columns so the UI can omit measurements available only in the CSV.
function recent(csv:string){
  // One header and zero or more numeric records arrive in ascending sequence order.
  const [header,...lines]=csv.trimEnd().split('\n');
  // Retain field names for readable event descriptions.
  const keys=header.split(',');
  return lines.reverse().map(line=>{
    // Each row combines interval totals with the state at the end of the interval.
    const values=line.split(',').map(Number);
    // Convert only the ten visible samples to named records.
    const r=Object.fromEntries(keys.map((key,i)=>[key,values[i]]));
    // Unsynchronized boots must stay distinguishable even at identical uptimes.
    const stamp=r.utc_s?new Date(r.utc_s*1000).toISOString().slice(0,19).replace('T',' ')+' UTC':'Boot '+r.boot_id+' · '+r.uptime_s+' s';
    // Group faults rather than logging every frame or USB transfer.
    const events=[r.interval_s===r.uptime_s&&('Restart: '+(services[r.restart]||'reset code '+r.reset)),
      services[r.health],r.radio===1&&'No SDR',!r.wifi&&'WiFi offline',!r.feed&&'Beast disconnected',
      r.wifi_disconnects&&r.wifi_disconnects+' WiFi disconnects',r.usb_disconnects&&r.usb_disconnects+' USB disconnects',
      r.usb_errors&&r.usb_errors+' USB errors',r.overruns&&r.overruns+' overruns',r.gaps&&r.gaps+' gaps',
      r.dropped&&r.dropped+' dropped blocks',r.gain_faults&&r.gain_faults+' gain faults'].filter(Boolean);
    return <div key={r.seq}><strong>{stamp}</strong>
      <p>{r.interval_s} s · {r.frames} frames · {r.sent} sent · {r.lost} lost</p>
      {events.length>0&&<p>{events.join(' · ')}</p>}</div>;
  });
}

// Keep recent history and full downloads separate from live status polling.
export function History({log}:{log:NonNullable<Info['history']>}){
  // Pin a download to the bounds in the snapshot at click time.
  const {first,last,state,invalid}=log;
  // Refresh recent records only when the SD worker publishes a new sequence.
  const [csv,setCsv]=useState('');
  // Avoid reparsing the same records on every live poll and export update.
  const entries=useMemo(()=>csv&&csv!=='error'?recent(csv):null,[csv]);
  // Track how many physical slots the browser has collected.
  const [done,setDone]=useState<number|null>(null);
  // Preserve the last export error until the next user request.
  const [error,setError]=useState(false);
  // Stop issuing requests if the user leaves System or the receiver restarts.
  const active=useRef(true);
  useEffect(()=>{active.current=true;return ()=>{active.current=false}},[]);
  useEffect(()=>{
    if(!last)return;
    // Ignore responses to an older status snapshot.
    let current=true;
    page(Math.max(first,last-9),last).then(data=>{if(current)setCsv(data)}).catch(()=>{if(current)setCsv('error')});
    return ()=>{current=false};
  },[first,last]);
  // Read oldest first to minimize the risk of the writer overtaking the export.
  async function download(){
    setError(false);setDone(0);
    try{
      // Keep the header only on the first page.
      const parts:string[]=[];
      for(let start=first;start<=last;start+=60){
        if(!active.current)return;
        if(busy.value||offline.value)throw Error();
        // Allow the final page to be shorter than one hour.
        const end=Math.min(last,start+59);
        // Use one request at a time on the shared management server.
        const data=await page(start,end);
        if(!active.current)return;
        parts.push(start===first?data:data.slice(data.indexOf('\n')+1));
        setDone(end-first+1);
        // Give forwarding and other HTTP clients time between full pages.
        if(end<last)await new Promise(resolve=>setTimeout(resolve,50));
      }
      // Save a single chronological file only after every page succeeds.
      const link=document.createElement('a');
      link.href=URL.createObjectURL(new Blob(parts,{type:'text/csv'}));
      link.download='receiver-'+first+'-'+last+'.csv';
      link.click();
      setTimeout(()=>URL.revokeObjectURL(link.href),60000);
    }catch{setError(true)}finally{setDone(null)}
  }
  return <section><h2>SD card history</h2><p>{states[state]}</p>
    {invalid>0&&<p>Skipped damaged records at startup: {invalid}.</p>}
    {last>0&&<><details><summary>Recent records</summary>
      {!csv?<p>Loading…</p>:csv==='error'?<p>Could not load recent records. Reload the page.</p>:entries}
    </details>
    <footer><button disabled={done!==null||busy.value||offline.value} onClick={download}>Download history (CSV)</button></footer>
    {done!==null&&<p>Keep System open. Reading record {done} of {last-first+1}.</p>}
    {error&&<p role="alert">Download stopped. Check the connection and try again.</p>}</>}
  </section>;
}
