import {useEffect,useMemo,useRef,useState} from 'preact/hooks';
import {loadHistory,page} from '../history';
import {Icon} from './Icon';
import {download as downloadIcon} from '../icons';
import {busy,offline,type Info} from '../api';

// Explain why the card stopped recording without hiding previously loaded rows.
const states:Record<string,string>={
  starting:'Preparing history. Recording starts after firmware confirmation.',
  recording:'',
  memory:'Not enough memory to record history. Restart the receiver.',
  mount:'No readable SD card. Check the FAT32 card and restart the receiver.',
  space:'Recording stopped to keep 10% of the card free. Free up space and restart.',
  conflict:'ADSB.HST has a different format or is incomplete. Back it up and rename it before restarting.',
  read:'The receiver could not read history. Check the card and restart.',
  write:'Recording stopped because the card did not save the record. Check the card and restart.',
  limit:'The log reached its sequence limit. Archive ADSB.HST and restart with a new file.'
};
// Match the service codes in firmware/main/system/health.h.
const services=['','USB capture','Decoder','Beast sender','Network manager','HTTP service','USB disabled','Unsupported SDR','Manual'];

// Keep one horizontal slot per recorded interval, even when a row is damaged.
type Sample=Record<string,number>;
// Use the receiver clock only after synchronization.
function stamp(r:Sample){
  return r.utc_s?new Date(r.utc_s*1000).toISOString().slice(0,19).replace('T',' ')+' UTC':'Boot '+r.boot_id+' · '+r.uptime_s+' s';
}
// Keep missing samples and link status separate from received message rates.
function plot(rows:(Sample|null)[]){
  // Use actual durations, including partial first intervals after a reboot.
  const rates=rows.map(r=>r?.interval_s?r.frames/r.interval_s:null);
  // A measured zero still contributes to the range.
  const values=rates.filter((n):n is number=>n!==null);
  if(!values.length)return <p>No usable intervals in this range.</p>;
  // Scale bars from zero to the highest observed rate.
  const peak=Math.max(...values),width=720/rows.length;
  // Distinguish unavailable records from services sampled without a connection.
  const bands=[['No reading',rates.map(n=>n===null)],['Network offline',rows.map(r=>!!r&&!r.wifi)],
    ['Beast disconnected',rows.map(r=>r?.feed===3)],['Restart',rows.map(r=>!!r&&r.uptime_s===r.interval_s)]] as const;
  // Coalesce adjacent marks into readable sequence ranges for nonvisual use.
  const oldest=rows.find(r=>r!==null)!;
  // Derive the first sequence even if the oldest requested slot is missing.
  const first=oldest.seq-rows.indexOf(oldest);
  // Fall back to sequence numbers before clock synchronization.
  function label(i:number){
    // Show the date as well as the time if the chart spans several boots.
    const row=rows[i];
    return row?.utc_s?stamp(row):'#'+(first+i);
  }
  return <>
    <p>Mode S messages/s · {Math.min(...values).toFixed(1)} minimum · {peak.toFixed(1)} peak</p>
    <svg class="plot" viewBox="0 0 720 136" preserveAspectRatio="none" role="img" aria-label="Average messages per second by interval, oldest first">
      {rates.map((n,i)=>{
        // A tick at the baseline distinguishes zero from a gap.
        const height=n===null?0:Math.max(2,132*n/(peak||1));
        return <rect key={i} x={i*width} width={width*.9} y={136-height} height={height}/>;
      })}
    </svg>
    {bands.map(([name,marks])=>{
      if(!marks.some(Boolean))return null;
      // Preserve separate outages rather than counting an entire span as offline.
      const ranges:string[]=[];
      for(let i=0;i<marks.length;i++)if(marks[i]){
        // Join only adjoining samples with the same condition.
        const start=i;
        while(marks[i+1])i++;
        ranges.push(start===i?String(first+i):first+start+' to '+(first+i));
      }
      return <div key={name}><svg class="band" aria-hidden="true" viewBox="0 0 720 8" preserveAspectRatio="none">
        {marks.map((on,i)=>on&&<rect key={i} x={i*width} width={width} height="8"/>)}</svg>
        <small>{name} · {ranges.length>4?ranges.length+' periods':'#'+ranges.join(', ')}</small></div>;
    })}
    <div class="pair"><small>{label(0)}</small><small>{label(rows.length-1)}</small></div>
    <details><summary>Interval details</summary>{rows.slice().reverse().map(r=>r&&record(r))}</details>
  </>;
}
// Include end-of-interval service readings alongside interval totals.
function record(r:Sample){
    // Group faults rather than logging every frame or USB transfer.
    const events=[r.interval_s===r.uptime_s&&('Restart: '+(services[r.restart]||'reset code '+r.reset)),
      services[r.health],r.radio===1&&'No SDR',!r.wifi&&'Network offline',r.feed===3&&'Beast disconnected',
      r.wifi_disconnects&&r.wifi_disconnects+' link disconnects',r.usb_disconnects&&r.usb_disconnects+' USB disconnects',
      r.usb_errors&&r.usb_errors+' USB errors',r.overruns&&r.overruns+' overruns',r.gaps&&r.gaps+' gaps',
      r.dropped&&r.dropped+' dropped blocks',r.gain_faults&&r.gain_faults+' gain faults'].filter(Boolean);
    return <div key={r.seq}><strong>#{r.seq} · {stamp(r)}</strong>
      <p>{r.interval_s} s · {r.frames} frames{(r.feed===1||r.feed===3||r.sent>0||r.lost>0)&&
        <> · {r.sent} sent · {r.lost} lost</>}{r.feed===0&&' · Beast setting unknown'}{r.feed===2&&' · Beast disabled'}</p>
      {events.length>0&&<p>{events.join(' · ')}</p>}</div>;
}

// Read history only on Overview. Never infer uninterrupted wall time across restarts.
export function History({log}:{log:NonNullable<Info['history']>}){
  // Each interval normally spans a minute.
  const {first,last,state}=log;
  // Fit the overview to one hour by default.
  const [count,select]=useState(60);
  // Retry independently of the next SD write.
  const [attempt,retry]=useState(0);
  // Keep loading, error and empty states distinct.
  const [rows,setRows]=useState<(Sample|null)[]|'error'|null>(null);
  // Reuse the same SVG between one-second device snapshots.
  const chart=useMemo(()=>Array.isArray(rows)?plot(rows):null,[rows]);
  useEffect(()=>{
    if(!last)return;
    // Cancel the old range when navigating away or changing the selection.
    const controller=new AbortController();
    loadHistory(first,last,count,controller.signal).then(data=>{if(!controller.signal.aborted)setRows(data)})
      .catch(()=>{if(!controller.signal.aborted)setRows('error')});
    return ()=>controller.abort();
  },[first,last,count,attempt]);
  return <section><div class="pair"><h2>Message history</h2>
    {!!last&&<div class="seg" role="group" aria-label="Recent intervals">{[15,60,360].map(n=><button key={n} aria-pressed={n===count}
      onClick={()=>{if(n!==count){setRows(null);select(n)}}}>{n===15?'15 min':n===60?'1 hour':'6 hours'}</button>)}</div>}</div>
    {!last?<p>{states[state]||'Waiting for the first SD card record.'}</p>:<>
      {states[state]&&<p>{states[state]}</p>}<small>One bar per recorded interval, usually one minute.</small>
      {rows==='error'?<p role="alert">Could not read the SD card history. <button onClick={()=>{setRows(null);retry(attempt+1)}}>Retry</button></p>:
        rows?chart:<p role="status">Loading history…</p>}
    </>}
  </section>;
}

// Keep exports independent of the chart window and its reads.
export function Storage({log}:{log:NonNullable<Info['history']>}){
  // Pin export bounds when the user starts the download.
  const {first,last,state,invalid}=log;
  // Track how many physical slots the browser has collected.
  const [done,setDone]=useState<number|null>(null);
  // Preserve the last export error until the next user request.
  const [error,setError]=useState(false);
  // Stop issuing requests if the user leaves Diagnostics or the receiver restarts.
  const active=useRef(true);
  useEffect(()=>{active.current=true;return ()=>{active.current=false}},[]);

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
  return <section><h2>SD card history</h2>{states[state]&&<p>{states[state]}</p>}
    {invalid>0&&<p>Skipped damaged records at startup: {invalid}.</p>}
    {last>0&&<>
    <footer><button disabled={done!==null||busy.value||offline.value} onClick={download}><Icon i={downloadIcon}/>Download history (CSV)</button></footer>
    {done!==null&&<p>Keep Diagnostics open. Reading record {done} of {last-first+1}.</p>}
    {error&&<p role="alert">Download stopped. Check the connection and try again.</p>}</>}
  </section>;
}
