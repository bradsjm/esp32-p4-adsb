import {exclusive} from './api';

// Match the CSV header in firmware/main/history/history.c so field names stay unchanged.
const header='seq,utc_s,boot_id,uptime_s,interval_s,reset,restart,radio,health,wifi,feed,rssi_dbm,gain_tenth_db,sps,mean_us,peak_us,blocks,frames,df17_18,dropped,gaps,usb_errors,overruns,usb_disconnects,wifi_disconnects,connections,sent,lost,gain_changes,gain_faults,heap_min';
// Keep the firmware column order for positional parsing.
const columns=header.split(',');
// Identify the only signed field in the history schema.
const rssi=columns.indexOf('rssi_dbm');
// Accept up to ten unsigned digits for the firmware's 32-bit fields.
const unsigned=/^\d{1,10}$/;
// Preserve signed signal strength within the same 32-bit digit limit.
const signed=/^-?\d{1,10}$/;

// Keep one slot per sequence. A null slot is a missing or damaged record.
type Rows=(Record<string,number>|null)[];
// Share the newest slots between both history charts, so that a saved record costs one small request.
let cache:{
  // Identify the receiver start that supplied the rows, because the card can change between starts.
  boot:number|undefined;
  // Bind the rows to the sequence of their first slot.
  first:number;rows:Rows;
}|null=null;
// Bound the cache to the longest chart period.
const CACHE_ROWS=360;

// Download one bounded CSV page with a finite timeout and optional cancellation.
export function page(first:number,last:number,signal?:AbortSignal):Promise<string>{
  return exclusive(async()=>{
    // Stop a page that was cancelled in the queue before it can reach the network.
    if(signal?.aborted)throw new DOMException('Aborted','AbortError');
    // Captive browsers may lack AbortSignal.timeout.
    const controller=new AbortController();
    // Never leave a download waiting on a disconnected receiver.
    const timer=setTimeout(()=>controller.abort(),5000);
    // Forward caller cancellation through the request signal.
    const cancel=()=>controller.abort();
    signal?.addEventListener('abort',cancel);
    try{
      // Reject captive redirects and expired ranges instead of saving an incomplete export.
      const response=await fetch('/api/history.csv?first='+first+'&last='+last,{cache:'no-store',signal:controller.signal});
      if(!response.ok||!response.headers.get('content-type')?.startsWith('text/csv'))throw Error();
      return await response.text();
    }finally{
      clearTimeout(timer);
      signal?.removeEventListener('abort',cancel);
    }
  });
}

// Load the newest count history slots inside first through last, oldest first. Request only slots that are not cached.
export async function loadHistory(boot:number|undefined,first:number,last:number,count:number,signal:AbortSignal):Promise<Rows>{
  // Keep the requested tail within the retained sequence range.
  const start=Math.max(first,last-Math.floor(count)+1);
  // Return an empty list for an empty file or an invalid window.
  if(first<1||last<1||count<1||start>last)return [];
  // Name the slot after the cached rows.
  const next=cache?cache.first+cache.rows.length:0;
  // Extend only rows from the same start that adjoin or overlap the requested range.
  const kept=cache&&cache.boot===boot&&start<=next&&last>=next-1?cache:{boot,first:start,rows:[]};
  // Read a longer period first, then the records saved since the last load.
  const older=await read(start,kept.first-1,signal);
  // Continue directly after the kept rows.
  const newer=await read(kept.first+kept.rows.length,last,signal);
  // Replace the cache only after every page succeeds.
  const rows=[...older,...kept.rows,...newer].slice(-CACHE_ROWS);
  cache={boot,first:last-rows.length+1,rows};
  return rows.slice(start-last-1);
}

// Read first through last in pages, oldest first. An empty range needs no request.
async function read(first:number,last:number,signal:AbortSignal):Promise<Rows>{
  // Keep one position per requested sequence so gaps remain visible.
  const rows:Rows=Array.from({length:Math.max(0,last-first+1)},()=>null);
  // Read sequential firmware-sized pages from oldest to newest.
  for(let begin=first;begin<=last;begin+=60){
    // Bound each page by the firmware limit and the requested end.
    const end=Math.min(last,begin+59);
    // Use the shared download helper for cancellation and finite timeouts.
    const csv=await page(begin,end,signal);
    // Separate the header from the ascending numeric records.
    const [head,...lines]=csv.trimEnd().split('\n');
    // Reject a response that does not match the firmware history schema.
    if(head!==header)throw Error();
    for(const line of lines){
      // Parse each row by schema position without renaming fields.
      const fields=line.split(',');
      // Ignore malformed rows so that slot stays null.
      if(fields.length!==columns.length)continue;
      // Require unsigned counts and a signed RSSI value.
      if(!fields.every((value,i)=>(i===rssi?signed:unsigned).test(value)))continue;
      // Convert validated decimal fields without overflowing the 32-bit schema.
      const values=fields.map(Number);
      // Reject values outside the firmware's 32-bit word ranges.
      if(!values.every((value,i)=>i===rssi?value>=-2147483648&&value<=2147483647:value>=0&&value<=4294967295))continue;
      // Place the record by sequence so missing slots remain gaps.
      const seq=values[0];
      // Ignore rows outside this page or with an invalid sequence.
      if(seq<begin||seq>end)continue;
      // Keep every raw column name and its numeric value unchanged.
      const record=Object.fromEntries(columns.map((key,i)=>[key,values[i]]));
      rows[seq-first]=record;
    }
  }
  return rows;
}
