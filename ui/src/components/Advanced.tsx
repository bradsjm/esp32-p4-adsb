import {useState} from 'preact/hooks';
import {offline,saveSettings,type DecoderOptions,type Info} from '../api';
import {useSettings} from './Settings';
import {Icon} from './Icon';
import {fault} from '../icons';

// Match the three complete decoder masks accepted by the receiver.
const profiles=[
  [15,'Conservative','Decodes messages without changing any bits.'],
  [63,'Balanced','Adds single-bit and header repair.'],
  [383,'Maximum recovery','Adds weak-bit and two-bit repair.'],
] as const;

// Keep the counter index with each feature, independent of display order.
const features=[
  [0,'Remember more aircraft','A larger address list helps identify later replies.','retained replies','moderate'],
  [1,'Retry missed messages','Tries reading the signal slightly earlier or later when the first attempt fails.','recovered messages','moderate'],
  [2,'Air-to-air replies','Collision avoidance replies do not add map positions.','air-to-air replies','low'],
  [3,'Weak signals','Interference increases the workload.','recovered messages','high'],
  [4,'Single-bit repair','Only for broadcasts from known aircraft.','repair candidates','low'],
  [5,'Damaged message headers','Recovers ADS-B broadcasts misidentified as another message type.','header candidates','low'],
  [8,'Weak-bit broadcast repair (DF17/18)','Uses bit confidence and nearby timing for known aircraft only.','repair candidates',null],
  [6,'Two-bit repair','Repairs only weak-bit pairs. Increases the chance of accepting an incorrect message.','repair candidates',null],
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
function Cost({cost}:{cost:keyof typeof costs|null}){
  if(cost===null)return <span class="cost">CPU cost: unmeasured</span>;
  return <span class="cost"><span class="segments" aria-hidden="true">{[1,2,3].map(n=><i key={n} class={n<=costs[cost]?'on':undefined}/>)}</span>CPU cost: {cost}</span>;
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
  // Keep live measurements labelled even when the user previews another profile.
  const active=profiles.find(([value])=>value===o.active);
  // Show only the selected features, never another profile's counts.
  const preview=mask!==o.requested;
  return <div class="cols"><section>
    <div class="pair broadcast-period"><h2>ADS-B broadcasts</h2><div class="seg" role="group" aria-label="Measurement period">
      {(['m15','h1','session'] as const).map((p,i)=><button key={p} aria-pressed={period===p} onClick={()=>select(p)}>{['15 min','1 hour','Session'][i]}</button>)}
    </div></div>
    {ready?<>
      <p>Profile in use: <strong>{active?.[1]}</strong></p>
      {(period==='session'||o.elapsed_s<(period==='m15'?900:3600))&&<p>Session: {Math.floor(o.elapsed_s/60)} min {o.elapsed_s%60} s</p>}
      <div class="pair metric"><strong>{w.stock_es.toLocaleString()} normal</strong><strong>{w.extra_es.toLocaleString()} extra{gain(w.extra_es,w.stock_es)}</strong></div>
      <div class="bar">{w.stock_es>0&&<i style={{flex:w.stock_es}}/>}{w.extra_es>0&&<i class="extra" style={{flex:w.extra_es}}/>}</div>
    </>:<p role="status">{pending?'Waiting for samples to activate the profile.':waiting?'Waiting for receiver.':'Collecting data…'}</p>}
    <div class="pair metric timing"><span>Mean processing time per block</span>
      <strong class={over?'state bad':undefined}>{over&&<Icon i={fault}/>}{budget!==null?budget.toFixed(1)+'% of block time':waiting?'Unavailable':'Measuring…'}</strong></div>
    <div class="bar" aria-hidden="true"><i class={over?'over':undefined} style={{width:Math.min(100,budget??0)+'%'}}/></div>
    <p>{budget===null?'Block interval: 3,413 µs':decoder.mean_us+' of 3,413 µs'}{over&&'. Processing exceeds the block time.'}{over&&o.active!==15&&' Select a profile with fewer features.'}</p>
  </section>
  <form onSubmit={e=>{e.preventDefault();void save(()=>saveSettings('/api/decoder',{mask},d=>{
    // Counts remain hidden until the worker acknowledges the verified request.
    const next=d.receiver.decoder.options;
    return next.requested===mask&&next.saved===mask;
  }))}}><fieldset disabled={disabled}>
    <h2 id="decoder-profile">Decoder profile</h2>
    <fieldset class="modes profiles" aria-labelledby="decoder-profile">
      {profiles.map(([value,name,description])=><label key={value}>
        <input type="radio" name="profile" value={value} checked={mask===value} required
          onChange={()=>edit(value)}/>
        <span><strong>{name}</strong>{value===63&&' (default)'}<small>{description}</small></span>
      </label>)}
    </fieldset>
    <p>Saving a different profile resets the counts.</p>
    {actions}
    <h3>{preview?'Enabled after saving':pending?'Enabled on activation':'Enabled features'}</h3>
    <ul class="features">{features.map(([i,name,description,unit,cost])=>mask&(1<<i)?<li key={i}>
      <strong>{name}</strong>
      <small>{description}</small>
      <span class="worth"><Cost cost={cost}/>{ready&&!preview&&<span>{w.counts[i].toLocaleString()} {unit}
        {w.es_counts[i]>0&&w.es_counts[i]!==w.counts[i]?', '+w.es_counts[i].toLocaleString()+' broadcasts':''}
        {gain(w.es_counts[i],w.stock_es)}</span>}</span>
    </li>:null)}</ul>
  </fieldset></form></div>;
}
