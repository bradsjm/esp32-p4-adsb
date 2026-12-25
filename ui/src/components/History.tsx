import {useEffect,useMemo,useRef,useState} from 'preact/hooks';
import {loadHistory,page} from '../history';
import {Icon} from './Icon';
import {download as downloadIcon} from '../icons';
import {busy,offline,type Info} from '../api';
import {db} from './Receiver';
import {levels} from './WifiPicker';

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
// Bind loaded records to the sequence of their first slot.
type Loaded={first:number;rows:(Sample|null)[]};
// Use the receiver clock only after synchronization. Show it in the browser's time zone.
function stamp(r:Sample){
  return r.utc_s?new Date(r.utc_s*1000).toLocaleString(undefined,{year:'numeric',month:'short',day:'numeric',hour:'2-digit',minute:'2-digit',second:'2-digit',timeZoneName:'short'}):
    'Boot '+r.boot_id+', '+r.uptime_s+' s';
}
// Use the actual duration, including a partial first interval after a reboot.
function rateOf(r:Sample|null){return r?.interval_s?r.frames/r.interval_s:null}
// Older records use zero for both an unknown gain and 0 dB.
function gainOf(r:Sample){return r.gain_tenth_db?db(r.gain_tenth_db):'Unknown or 0 dB'}
// Compare the current rate with the range of recent interval averages.
function reference(rows:(Sample|null)[]){
  // A measured zero is part of the range. A missing record is not.
  const rates=rows.map(rateOf).filter((n):n is number=>n!==null);
  return rates.length?{count:rates.length,min:Math.min(...rates),max:Math.max(...rates)}:null;
}
// Show where the current rate falls within the recorded range.
function Range({rows,rate}:{rows:(Sample|null)[];rate:number|null}){
  // Without a valid record there is no range to show.
  const r=reference(rows);
  if(!r)return null;
  // Keep an outside rate at the nearest end and name its position.
  const span=r.max-r.min,place=rate===null||!span?null:Math.min(100,Math.max(0,100*(rate-r.min)/span));
  // Compare against a flat range as well.
  const side=rate===null?'':rate>r.max?', above this range':rate<r.min?', below this range':'';
  return <div class="range"><p>Last {r.count} recorded intervals: {span?r.min.toFixed(1)+' to '+r.max.toFixed(1):r.min.toFixed(1)} messages/s</p>
    {span>0&&<div class="gauge" aria-hidden="true"><i/>{place!==null&&<b style={{left:place+'%'}}/>}</div>}
    {rate!==null&&<small>Now {rate.toFixed(1)} messages/s{side}</small>}</div>;
}
// Draw one step per slot in a 720-unit wide plot. Start a new segment after every gap.
function trace(values:(number|null)[],low:number,high:number,height:number){
  // Give every slot the same width as the other plots.
  const width=720/values.length;
  // Join only adjoining slots with a value.
  let path='';
  values.forEach((n,i)=>{
    if(n===null)return;
    // Invert the scale for SVG coordinates.
    const y=(height*(high-n)/(high-low)).toFixed(2);
    path+=(i&&values[i-1]!==null?'V'+y:'M'+(i*width).toFixed(2)+' '+y)+'H'+((i+1)*width).toFixed(2);
  });
  return path;
}
// Draw numeric gain as steps. Skip tuner AGC and ambiguous zeros.
function gains(rows:(Sample|null)[]){
  // Keep one value per slot so both plots share the same horizontal positions.
  const steps=rows.map(r=>r&&r.gain_tenth_db>0&&r.gain_tenth_db!==590?r.gain_tenth_db/10:null);
  // Exclude unplotted slots from the scale.
  const known=steps.filter((n):n is number=>n!==null);
  if(!known.length)return null;
  // Leave one decibel around the observed range so a constant gain stays visible.
  const low=Math.max(0,Math.floor(Math.min(...known)-1)),high=Math.ceil(Math.max(...known)+1);
  return {low,high,path:trace(steps,low,high,60)};
}
// Mark the slots of each condition and name their sequences.
function marks(first:number,bands:readonly (readonly [string,boolean[]])[]){
  return bands.map(([name,slots])=>{
    if(!slots.some(Boolean))return null;
    // Align the marks with the plot above.
    const width=720/slots.length;
    // Preserve separate outages rather than counting an entire span as offline.
    const ranges:string[]=[];
    for(let i=0;i<slots.length;i++)if(slots[i]){
      // Join only adjoining samples with the same condition.
      const start=i;
      while(slots[i+1])i++;
      ranges.push(start===i?String(first+i):first+start+' to '+(first+i));
    }
    return <div key={name}><svg class="band" aria-hidden="true" viewBox="0 0 720 8" preserveAspectRatio="none">
      {slots.map((on,i)=>on&&<rect key={i} x={i*width} width={width} height="8"/>)}</svg>
      <small>{name}: {ranges.length>4?ranges.length+' periods':'#'+ranges.join(', ')}</small></div>;
  });
}
// Name an end of the range even without a synchronized clock.
function end({first,rows}:Loaded,i:number){return rows[i]?.utc_s?stamp(rows[i]!):'#'+(first+i)}
// Keep missing samples and link status separate from received message rates.
function plot({first,rows}:Loaded){
  // Keep one rate per slot, or null without a usable record.
  const rates=rows.map(rateOf),range=reference(rows);
  // Scale bars from zero to the highest observed rate.
  const peak=range?.max||1,width=720/rows.length,gain=gains(rows);
  // Distinguish unavailable records from services sampled without a connection.
  const bands=[['No reading',rates.map(n=>n===null)],['Network offline',rows.map(r=>!!r&&!r.wifi)],
    ['Beast disconnected',rows.map(r=>r?.feed===3)],['Restart',rows.map(r=>!!r&&r.uptime_s===r.interval_s)],
    ['Tuner AGC',rows.map(r=>r?.gain_tenth_db===590)],['Gain unknown or 0 dB',rows.map(r=>r?.gain_tenth_db===0)]] as const;
  // Separate the plots from the marks so one cursor covers both plots.
  return {plots:<>
      <svg class="plot" viewBox="0 0 720 136" preserveAspectRatio="none" role="img" aria-label="Average messages per second by interval, oldest first">
        <path class="grid" d="M0 70H720"/>
        {rates.map((n,i)=>{
          // A tick at the baseline distinguishes zero from a gap.
          const height=n===null?0:Math.max(2,132*n/peak);
          return <rect key={i} x={i*width} width={width*.9} y={136-height} height={height}/>;
        })}
      </svg>
      <small class="title">{gain?'Gain, dB':'No numeric gain recorded'}</small>
      <svg class="line" viewBox="0 0 720 60" preserveAspectRatio="none" role="img" aria-label="Gain at the end of each interval, oldest first">{gain&&<path d={gain.path}/>}</svg></>,
    axis:<><div class="axis"><small>{range?peak.toFixed(1):''}</small><small>{range?(peak/2).toFixed(1):''}</small><small>0</small></div>
      <div class="axis"><small>{gain?.high}</small><small>{gain?.low}</small></div></>,
    marks:marks(first,bands),
    details:<details><summary>Interval details</summary>{rows.slice().reverse().map(r=>r&&record(r))}</details>};
}
// Group faults rather than logging every frame or USB transfer.
function events(r:Sample){
  return [r.interval_s===r.uptime_s&&('Restart: '+(services[r.restart]||'reset code '+r.reset)),
    services[r.health],r.radio===1&&'No SDR',!r.wifi&&'Network offline',r.feed===3&&'Beast disconnected',
    r.wifi_disconnects&&r.wifi_disconnects+' link disconnects',r.usb_disconnects&&r.usb_disconnects+' USB disconnects',
    r.usb_errors&&r.usb_errors+' USB errors',r.overruns&&r.overruns+' overruns',r.gaps&&r.gaps+' gaps',
    r.dropped&&r.dropped+' dropped blocks',r.gain_faults&&r.gain_faults+' gain faults'].filter(Boolean).join(', ');
}
// Include end-of-interval service readings alongside interval totals.
function record(r:Sample){
    return <div key={r.seq}><strong>#{r.seq}, {stamp(r)}</strong>
      <p>{r.interval_s} s, {r.frames} frames{(r.feed===1||r.feed===3||r.sent>0||r.lost>0)&&
        <>, {r.sent} sent, {r.lost} lost</>}{r.feed===0&&', Beast setting unknown'}{r.feed===2&&', Beast disabled'}</p>
      {events(r)&&<p>{events(r)}</p>}</div>;
}
// Inspect one interval by pointer, touch, buttons or keyboard.
function Chart({first,rows}:Loaded){
  // Redraw only when the visible records change, not on selection or live updates.
  const {plots,axis,marks,details}=useMemo(()=>plot({first,rows}),[first,rows]);
  // Keep the sequence, not the position, so a refresh cannot move the selection to another record.
  const [picked,pick]=useState<number|null>(null);
  // Follow the newest slot until the user selects one, and again after the selection leaves the range.
  const last=first+rows.length-1,seq=picked!==null&&picked>=first&&picked<=last?picked:last;
  // A missing slot still has a sequence number.
  const row=rows[seq-first],rate=rateOf(row);
  // Describe the measurement, including a slot without one.
  const reading=rate===null?'No reading':rate.toFixed(1)+' messages/s';
  // Select the interval whose column contains the pointer.
  function point(e:PointerEvent){
    // Both plots have the same width.
    const box=(e.currentTarget as HTMLElement).getBoundingClientRect();
    pick(first+Math.min(rows.length-1,Math.max(0,Math.floor((e.clientX-box.left)*rows.length/box.width))));
  }
  return <><small class="title">Messages/s</small>
    <div class="chart history"><div class="gutter">{axis}</div>
      <div class="plots" onPointerDown={point} onPointerMove={point}>{plots}
        <i class="cursor" aria-hidden="true" style={{left:100*(seq-first+.5)/rows.length+'%'}}/></div>
      <div class="marks">{marks}<div class="pair ends"><small>{end({first,rows},0)}</small><small>{end({first,rows},rows.length-1)}</small></div></div></div>
    <div class="inspect"><button type="button" aria-label="Previous interval" disabled={seq<=first} onClick={()=>pick(seq-1)}>Previous</button>
      <input type="range" aria-label="Selected interval" min={first} max={last} value={seq} aria-valuetext={(row?stamp(row):'#'+seq)+', '+reading} onInput={e=>pick(e.currentTarget.valueAsNumber)}/>
      <button type="button" aria-label="Next interval" disabled={seq>=last} onClick={()=>pick(seq+1)}>Next</button></div>
    <div class="readout"><strong>#{seq}{row&&', '+stamp(row)}</strong><p>{reading}{row&&'. Gain: '+gainOf(row)}</p>{row&&events(row)&&<p>{events(row)}</p>}</div>
    {details}</>;
}

// Load the newest records again whenever the receiver saves one. Mount this only on a visible page.
function useRecords({first,last}:NonNullable<Info['history']>,boot:number|undefined,need:number){
  // Retry independently of the next SD write.
  const [attempt,retry]=useState(0);
  // Keep the requested size with the rows, because a short log returns fewer rows.
  const [loaded,setLoaded]=useState<Loaded&{need:number}|null>(null);
  // Keep a failed refresh separate from the records that remain valid.
  const [failed,fail]=useState(false);
  useEffect(()=>{
    if(!last)return;
    // Cancel the old range when navigating away or changing the selection.
    const controller=new AbortController();
    loadHistory(boot,first,last,need,controller.signal).then(rows=>{
      if(controller.signal.aborted)return;
      setLoaded({first:last-rows.length+1,rows,need});fail(false);
    }).catch(()=>{if(!controller.signal.aborted)fail(true)});
    return ()=>controller.abort();
  },[boot,first,last,need,attempt]);
  return {loaded,failed,clear:()=>fail(false),again:()=>{fail(false);retry(attempt+1)}};
}
// Choose how many recorded intervals a chart shows. Each interval normally spans a minute.
function Periods({count,select}:{count:number;select:(n:number)=>void}){
  return <div class="seg" role="group" aria-label="Recent intervals">{[15,60,360].map(n=><button key={n} aria-pressed={n===count}
    onClick={()=>{if(n!==count)select(n)}}>{n===15?'15 min':n===60?'1 hour':'6 hours'}</button>)}</div>;
}
// Read history only on Overview. Never infer uninterrupted wall time across restarts.
export function History({log,boot,rate}:{log:NonNullable<Info['history']>;boot:number|undefined;rate:number|null}){
  // The storage state explains missing records.
  const {last,state}=log;
  // Fit the overview to one hour by default.
  const [count,select]=useState(60);
  // Always load enough slots for the one-hour reference range.
  const {loaded,failed,clear,again}=useRecords(log,boot,Math.max(60,count));
  // Keep the same array between live updates. Show the loaded records until a larger range arrives.
  const visible=useMemo(()=>{
    if(!loaded)return null;
    // Count back from the newest loaded slot.
    const rows=loaded.rows.slice(-count);
    return {first:loaded.first+loaded.rows.length-rows.length,rows};
  },[loaded,count]);
  // Name the pending range, because the chart still shows a shorter one.
  const pending=!!loaded&&loaded.need<count&&!failed;
  return <section class="history-card"><div class="pair"><h2>Message history</h2>
    {!!last&&<Periods count={count} select={n=>{clear();select(n)}}/>}</div>
    {!last?<p>{states[state]||'Waiting for the first SD card record.'}</p>:<>
      {states[state]&&<p>{states[state]}</p>}
      {loaded&&<Range rows={loaded.rows.slice(-60)} rate={rate}/>}
      {failed&&<p role="alert">Could not read the SD card history.{visible&&' The chart shows the records already loaded.'} <button onClick={again}>Retry</button></p>}
      {pending&&<small role="status">Loading more records…</small>}
      {visible?.rows.length?<Chart {...visible}/>:<div class="empty tall">{!failed&&<p role="status">Loading history…</p>}</div>}
    </>}
  </section>;
}

// Keep a fixed scale, so a change of one decibel looks small and the weak limit stays visible.
const TOP=-30,BOTTOM=-90,WEAK=-75;
// Show the Wi-Fi signal at the end of each recorded interval.
export function SignalHistory({log,boot}:{log:NonNullable<Info['history']>;boot:number|undefined}){
  // The storage state explains missing records.
  const {last,state}=log;
  // Match the default range of the message history.
  const [count,select]=useState(60);
  // Use the same reads as the message history.
  const {loaded,failed,clear,again}=useRecords(log,boot,count);
  // Show the loaded records until a larger range arrives.
  const rows=loaded?loaded.rows.slice(-count):[],shown={first:loaded?loaded.first+loaded.rows.length-rows.length:0,rows};
  // The firmware records zero without a connection.
  const signal=rows.map(r=>r?.wifi&&r.rssi_dbm<0?r.rssi_dbm:null),known=signal.filter((n):n is number=>n!==null);
  return <section class="trend"><div class="pair"><h2>Wi-Fi signal history</h2>{!!last&&<Periods count={count} select={n=>{clear();select(n)}}/>}</div>
    {(states[state]||!last)&&<p>{states[state]||'Waiting for the first SD card record.'}</p>}
    {failed&&<p role="alert">Could not read the SD card history. <button onClick={again}>Retry</button></p>}
    {!!last&&(!rows.length?<div class="empty">{!failed&&<p role="status">Loading history…</p>}</div>:<>
      <p>{known.length?levels(Math.min(...known),Math.max(...known))+'. The horizontal line is the weak signal limit, '+WEAK+' dBm.':'No signal recorded in this period.'}</p>
      <div class="chart"><div class="axis"><small>{TOP}</small><small>{BOTTOM}</small></div>
        <svg class="line" viewBox="0 0 720 100" preserveAspectRatio="none" role="img" aria-label="Wi-Fi signal in dBm at the end of each interval, oldest first">
          <path class="limit" d={'M0 '+100*(TOP-WEAK)/(TOP-BOTTOM)+'H720'}/><path d={trace(signal.map(n=>n===null?null:Math.min(TOP,Math.max(BOTTOM,n))),BOTTOM,TOP,100)}/></svg>
        <div class="marks">{marks(shown.first,[['No reading',rows.map(r=>!r)],['Network offline',rows.map(r=>!!r&&!r.wifi)],['Link disconnects',rows.map(r=>!!r?.wifi_disconnects)]])}
          <div class="pair ends"><small>{end(shown,0)}</small><small>{end(shown,rows.length-1)}</small></div></div></div></>)}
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
