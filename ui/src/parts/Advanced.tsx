import {useState} from 'preact/hooks';
import {offline,saveSettings,type DecoderOptions,type Info} from '../api';
import {useSettings} from './Settings';

// Compare per-option decode times in timing-p4.csv with all options off, or single-bit repair for two-bit repair.
const choices=[
  ["Remember more aircraft","A larger address list helps identify later replies.",'retained replies','moderate'],
  ["Retry missed messages","Tries reading the signal slightly earlier or later when the first attempt fails.",'recovered messages','moderate'],
  ["Air-to-air replies","Collision avoidance replies do not add map positions.",'air-to-air replies','low'],
  ["Weak signals","Interference increases the workload.",'recovered messages','high'],
  ["Single-bit repair","Only for broadcasts from known aircraft.",'repair candidates','low'],
  ["Damaged message headers","Recovers ADS-B broadcasts misidentified as another message type.",'header candidates','low'],
  ["Two-bit repair","Increases the chance of accepting an incorrect message.",'repair candidates','low'],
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

// Keep the selected options separate from the active generation's counts.
export function Advanced({decoder,options:o,locked}:Props){
  // A single range controls both totals and per-option credits.
  const [period,select]=useState<'m15'|'h1'|'session'>('m15');
  // The worker switches generations on the first accepted block.
  const pending=o.active!==o.requested,waiting=offline.value||!decoder.available||(!decoder.active&&o.generation!==0);
  // A measured zero requires at least one processed block.
  const ready=!waiting&&!pending&&o.generation!==0;
  // Separate experimental candidates from accepted broadcasts.
  const w=o[period];
  // A block contains 8192 pairs at 2.4 million pairs per second.
  const budget=decoder.mean_us===null?null:decoder.mean_us*100/3413.33;
  // Compare the selected mask with both copies of the configuration.
  const {value:mask,edit,disabled,actions,save}=useSettings(o.requested,o.requested===o.saved,locked||!decoder.available);
  // Preserve the protocol bit order when folding experimental options.
  function group(start:number){
    return choices.slice(start,start+4).map(([name,description,unit,cost],index)=>{
      // Two-bit repair requires single-bit repair.
      const i=start+index,bit=1<<i,blocked=i===6&&!(mask&16);
      return <label class="option" key={i}>
        <strong id={'name'+i}>{name}</strong>
        <input type="checkbox" role="switch" aria-labelledby={'name'+i} aria-describedby={'help'+i}
          checked={!!(mask&bit)} disabled={blocked} onChange={e=>edit(e.currentTarget.checked?mask|bit:mask&~(i===4?80:bit))}/>
        <small id={'help'+i}>CPU cost: {cost}. {description}{blocked?' Requires single-bit repair.':''}</small>
        {ready&&!!(o.active&bit)&&<span class="ok">{w.counts[i].toLocaleString()} {unit}
          {w.es_counts[i]>0&&w.es_counts[i]!==w.counts[i]?' · '+w.es_counts[i].toLocaleString()+' broadcasts':''}
          {gain(w.es_counts[i],w.stock_es)}</span>}
      </label>;
    });
  }
  return <><section>
    <div class="pair"><h2>ADS-B broadcasts</h2><div class="seg" role="group" aria-label="Measurement period">
      {(['m15','h1','session'] as const).map((p,i)=><button key={p} aria-pressed={period===p} onClick={()=>select(p)}>{['15 min','1 hour','Session'][i]}</button>)}
    </div></div>
    {ready?<>
      {(period==='session'||o.elapsed_s<(period==='m15'?900:3600))&&<p>Session: {Math.floor(o.elapsed_s/60)} min {o.elapsed_s%60} s</p>}
      <div class="pair metric"><strong>{w.stock_es.toLocaleString()} normal</strong><strong class="ok">{w.extra_es.toLocaleString()} extra{gain(w.extra_es,w.stock_es)}</strong></div>
      <div class="bar">{w.stock_es>0&&<i style={{flex:w.stock_es}}/>}{w.extra_es>0&&<i class="extra" style={{flex:w.extra_es}}/>}</div>
      <p>{w.experimental_es.toLocaleString()} experimental candidates outside these totals</p>
      {budget!==null&&<><div class="pair metric"><span>Mean processing time per block</span><strong>{budget.toFixed(1)}% of budget</strong></div>
        <div class="bar"><i class="budget" style={{width:Math.min(100,budget)+'%'}}/></div><p>{decoder.mean_us} of 3,413 µs</p></>}
    </>:<p role="status">{pending?'Waiting for samples to activate the selection.':waiting?'Waiting for receiver.':'Collecting data…'}</p>}
  </section>
  <form onSubmit={e=>{e.preventDefault();void save(()=>saveSettings('/api/decoder',{mask},d=>{
    // Counts remain hidden until the worker acknowledges the verified request.
    const next=d.receiver?.decoder?.options;
    return next?.requested===mask&&next.saved===mask;
  }))}}><fieldset disabled={disabled}>
    <div class="pair"><h2>Decoder options</h2><button type="button" onClick={()=>edit(0)} disabled={!mask}>Turn all off</button></div>
    {group(0)}
    <details><summary>Experimental options <small>{choices.slice(4).filter((_,i)=>mask&(16<<i)).length} selected</small></summary>
      <p>Beast forwards selected experimental replies. Repaired messages have no repair flag.</p>{group(4)}</details>
    <p>Changing the selection resets the session counts.</p>
    {actions}
  </fieldset></form></>;
}
