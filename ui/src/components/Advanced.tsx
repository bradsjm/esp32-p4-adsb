import {useState} from 'preact/hooks';
import {offline,saveSettings,type DecoderOptions,type Info} from '../api';
import {useSettings} from './Settings';
import {Icon} from './Icon';
import {fault} from '../icons';

// Use timing-p4.csv for measured options; leave unmeasured costs unset.
const choices=[
  ["Remember more aircraft","A larger address list helps identify later replies.",'retained replies','moderate'],
  ["Retry missed messages","Tries reading the signal slightly earlier or later when the first attempt fails.",'recovered messages','moderate'],
  ["Air-to-air replies","Collision avoidance replies do not add map positions.",'air-to-air replies','low'],
  ["Weak signals","Interference increases the workload.",'recovered messages','high'],
  ["Single-bit repair","Only for broadcasts from known aircraft.",'repair candidates','low'],
  ["Damaged message headers","Recovers ADS-B broadcasts misidentified as another message type.",'header candidates','low'],
  ["Two-bit repair","Repairs only weak-bit pairs; requires Single-bit repair and Weak-bit broadcast repair (DF17/18). Increases the chance of accepting an incorrect message.",'repair candidates',null],
  ["Older transponders (Mode A/C)","Reads identity codes or altitude. These replies have no aircraft address or position.",'legacy candidates','moderate'],
  ["Weak-bit broadcast repair (DF17/18)","Uses bit confidence and nearby timing for known aircraft only.",'repair candidates',null],
  ["Weak-bit all-call repair (DF11)","Repairs at most one bit for known aircraft only. Mode S all-call replies do not add map positions.",'all-call candidates',null],
] as const;

// Accept only a decoder with an available settings report.
type Props={
  // Read processing and loss information from the same poll.
  decoder:Info['receiver']['decoder'];
  // Keep drafts independent of the active values.
  options:DecoderOptions;
  // Block submissions during trial and recovery.
  locked:boolean;
};

// Order the measured costs for a three-step meter.
const costs={low:1,moderate:2,high:3};
// Show the relative cost with a word and a matching number of segments.
function Cost({id,cost}:{id:string;cost:keyof typeof costs|null}){
  if(cost===null)return <span class="cost" id={id}>CPU cost: unmeasured</span>;
  return <span class="cost" id={id}><span class="segments" aria-hidden="true">{[1,2,3].map(n=><i key={n} class={n<=costs[cost]?'on':undefined}/>)}</span>CPU cost: {cost}</span>;
}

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
  const budget=ready&&decoder.mean_us!==null?decoder.mean_us*100/3413.33:null;
  // A longer mean than one block interval cannot keep up with the samples.
  const over=budget!==null&&budget>100;
  // Compare the selected mask with both copies of the configuration.
  const {value:mask,edit,disabled,actions,save}=useSettings(o.requested,o.requested===o.saved,locked||!decoder.available);
  // Preserve the protocol bit order when folding experimental options.
  function group(start:number){
    return choices.slice(start,start===0?4:choices.length).map(([name,description,unit,cost],index)=>{
      // Match the firmware's single-bit and weak-bit broadcast prerequisites.
      const required=16|256;
      // Clearing either prerequisite also clears the two-bit selection.
      const i=start+index,bit=1<<i,clear=bit&required?bit|64:bit;
      return <label class="option" key={i}>
        <strong id={'name'+i}>{name}</strong>
        <input type="checkbox" role="switch" aria-labelledby={'name'+i} aria-describedby={'help'+i+' cost'+i}
          checked={!!(mask&bit)} disabled={bit===64&&(mask&required)!==required}
          onChange={e=>edit(e.currentTarget.checked?mask|bit:mask&~clear)}/>
        <small id={'help'+i}>{description}</small>
        <span class="worth"><Cost id={'cost'+i} cost={cost}/>{ready&&!!(o.active&bit)&&<span>{w.counts[i].toLocaleString()} {unit}
          {w.es_counts[i]>0&&w.es_counts[i]!==w.counts[i]?', '+w.es_counts[i].toLocaleString()+' broadcasts':''}
          {gain(w.es_counts[i],w.stock_es)}</span>}</span>
      </label>;
    });
  }
  return <div class="cols"><section>
    <div class="pair"><h2>ADS-B broadcasts</h2><div class="seg" role="group" aria-label="Measurement period">
      {(['m15','h1','session'] as const).map((p,i)=><button key={p} aria-pressed={period===p} onClick={()=>select(p)}>{['15 min','1 hour','Session'][i]}</button>)}
    </div></div>
    {ready?<>
      {(period==='session'||o.elapsed_s<(period==='m15'?900:3600))&&<p>Session: {Math.floor(o.elapsed_s/60)} min {o.elapsed_s%60} s</p>}
      <div class="pair metric"><strong>{w.stock_es.toLocaleString()} normal</strong><strong>{w.extra_es.toLocaleString()} extra{gain(w.extra_es,w.stock_es)}</strong></div>
      <div class="bar">{w.stock_es>0&&<i style={{flex:w.stock_es}}/>}{w.extra_es>0&&<i class="extra" style={{flex:w.extra_es}}/>}</div>
    </>:<p role="status">{pending?'Waiting for samples to activate the selection.':waiting?'Waiting for receiver.':'Collecting data…'}</p>}
    <div class="pair metric timing"><span>Mean processing time per block</span>
      <strong class={over?'state bad':undefined}>{over&&<Icon i={fault}/>}{budget!==null?budget.toFixed(1)+'% of block time':waiting?'Unavailable':'Measuring…'}</strong></div>
    <div class="bar" aria-hidden="true"><i class={over?'over':undefined} style={{width:Math.min(100,budget??0)+'%'}}/></div>
    <p>{budget===null?'Block interval: 3,413 µs':decoder.mean_us+' of 3,413 µs'}{over&&'. Processing exceeds the block time. Turn off a decoder option.'}</p>
  </section>
  <form onSubmit={e=>{e.preventDefault();void save(()=>saveSettings('/api/decoder',{mask},d=>{
    // Counts remain hidden until the worker acknowledges the verified request.
    const next=d.receiver.decoder.options;
    return next.requested===mask&&next.saved===mask;
  }))}}><fieldset disabled={disabled}>
    <div class="pair"><h2>Decoder options</h2><button type="button" onClick={()=>edit(0)} disabled={!mask}>Turn all off</button></div>
    {group(0)}
    <details><summary>Experimental options <small>{choices.slice(4).filter((_,i)=>mask&(16<<i)).length} selected</small></summary>
      {group(4)}</details>
    <p>Changing the selection resets the session counts.</p>
    {actions}
  </fieldset></form></div>;
}
