import {useState} from 'preact/hooks';
import {busy,offline,setDecoder,type DecoderOptions,type Info} from '../api';

// Compare per-option decode times in timing-p4.csv with all options off, or single-bit repair for two-bit repair.
const choices=[
  ["Remember more aircraft","Keeps track of aircraft that would otherwise replace each other in memory. This helps the receiver recognize later replies.",'retained replies','moderate'],
  ["Retry missed messages","Tries reading the signal slightly earlier or later when the first attempt fails.",'recovered messages','moderate'],
  ["Air-to-air replies","Reads replies aircraft send to nearby aircraft for collision avoidance. These replies do not add map positions.",'air-to-air replies','low'],
  ["Weak signals","Looks for fainter message starts. Interference increases the workload.",'recovered messages','high'],
  ["Single-bit repair","Tries to fix one wrong bit in a broadcast from an aircraft the receiver already knows.",'repair candidates','low'],
  ["Damaged message headers","Tries to recognize an ADS-B broadcast when damage at the start makes it look like another message type.",'header candidates','low'],
  ["Two-bit repair","Tries to fix two errors after single-bit repair fails. This increases the chance of accepting an incorrect message.",'repair candidates','low'],
  ["Older transponders (Mode A/C)","Reads identity codes or altitude from older transponders. These replies have no aircraft address or position.",'legacy candidates','moderate'],
] as const;

// Accept only a decoder with an available settings report.
type Props={
  // Read processing and loss information from the same poll.
  decoder:NonNullable<NonNullable<Info['receiver']>['decoder']>;
  // Keep drafts independent of the active values.
  options:DecoderOptions;
  // Block submissions during trial and recovery.
  locked:boolean;
};

// Compare only broadcasts against ordinary broadcasts.
function gain(count:number,stock:number){
  return stock&&count?' (+'+(100*count/stock).toFixed(1)+'%)':'';
}

// Apply changes explicitly and show only the active configuration's credits.
export function Advanced({decoder,options:o,locked}:Props){
  // A null draft follows other clients until the first local edit.
  const [draft,edit]=useState<number|null>(null);
  // One time range controls the summary and all option rows.
  const [period,select]=useState<'m15'|'h1'|'session'>('m15');
  // Preserve edits while the receiver publishes fresh statistics.
  const mask=draft??o.requested;
  // Keep the submitted configuration separate from a pending worker change.
  const pending=o.active!==o.requested;
  // Never display cached counts as current after loss of connectivity.
  const waiting=offline.value||!decoder.available||(!decoder.active&&o.generation!==0);
  // Use the first block, not the first message, to establish a measured zero.
  const ready=!waiting&&!pending&&o.generation!==0;
  // Use the selected window for all comparisons.
  const w=o[period];
  // A partial window cannot cover more than the elapsed session.
  const partial=period==='session'||o.elapsed_s<(period==='m15'?900:3600);
  // Disable writes independently of whether there are messages.
  const disabled=locked||busy.value||offline.value||!decoder.available;
  // Read back settings before relinquishing the local draft.
  async function apply(save:boolean){if(await setDecoder(mask,save))edit(null)}
  return <div class="advanced">
    <section><h2>Reception</h2>
      <label>Measurement period<select value={period} onChange={e=>select(e.currentTarget.value as typeof period)}>
        <option value="m15">Last 15 minutes</option><option value="h1">Last hour</option><option value="session">Since applied</option>
      </select></label>
      {ready?<>
        {partial&&<p>Since applied: {Math.floor(o.elapsed_s/60)} min {o.elapsed_s%60} s</p>}
        <div class="row"><span>Normal broadcasts</span><strong>{w.stock_es.toLocaleString()}</strong></div>
        <div class="row"><span>Extra broadcasts</span><strong class="ok">{w.extra_es.toLocaleString()}{gain(w.extra_es,w.stock_es)}</strong></div>
        <div class="row"><span>Experimental broadcasts</span><strong>{w.experimental_es.toLocaleString()} candidates</strong></div>
        <div class="row"><span>Current block time</span><strong>{decoder.mean_us===null?'Collecting data…':(decoder.mean_us*100/3413.33).toFixed(1)+'% of budget'}</strong></div>
        <div class="row"><span>Dropped blocks since boot</span><strong>{decoder.dropped.toLocaleString()}</strong></div>
      </>:<p role="status">{waiting?'Waiting for receiver':pending?'Waiting for settings to take effect.':'Collecting data…'}</p>}
    </section>
    {[0,4].map(start=><section key={start}>
      <h2>{start?'Experimental':'Decoder options'}</h2>
      <p>{start?'Experimental messages stay out of the feed.':'Applying a different selection restarts all message counts.'}</p>
      {!start&&<p>CPU cost estimates compare options on the same signal. Actual cost depends on traffic and which options you combine.</p>}
      {choices.slice(start,start+4).map(([name,description,unit,cost],index)=>{
        // Match the switch and measured count to the same protocol bit.
        const i=start+index,bit=1<<i;
        // Clear two-bit repair when its prerequisite is turned off.
        const blocked=i===6&&!(mask&16);
        return <label class="option" key={i}>
          <strong id={'name'+i}>{name}</strong>
          <input type="checkbox" role="switch" aria-labelledby={'name'+i} aria-describedby={'help'+i}
            checked={!!(mask&bit)} disabled={disabled||blocked} onChange={e=>edit(e.currentTarget.checked?mask|bit:mask&~(i===4?80:bit))}/>
          <small id={'help'+i}><b>CPU cost: {cost}.</b> {description}{blocked?' Requires single-bit repair.':''}</small>
          {ready&&!!(o.active&bit)&&<span class="ok">{w.counts[i].toLocaleString()} {unit}
            {w.es_counts[i]>0&&w.es_counts[i]!==w.counts[i]?' · '+w.es_counts[i].toLocaleString()+' broadcasts':''}
            {gain(w.es_counts[i],w.stock_es)}</span>}
        </label>;
      })}
    </section>)}
    <p>After restart: {o.saved===null?'unknown':choices.filter((_,i)=>o.saved!&(1<<i)).map(c=>c[0]).join(', ')||'all options off'}</p>
    {mask!==o.requested&&<p role="status">Unapplied changes. Counts reflect the active settings.</p>}
    <footer><button disabled={disabled} onClick={()=>edit(0)}>Restore defaults</button>
      <button disabled={disabled} onClick={()=>apply(false)}>Apply for this boot</button>
      <button class="primary" disabled={disabled} onClick={()=>apply(true)}>Apply and save</button></footer>
  </div>;
}
