import {useLayoutEffect,useRef} from 'preact/hooks';
import {saveSettings,type Info,type Reading} from '../api';
import {useSettings} from './Settings';
import {LiveTrend} from './LiveTrend';
import {Icon} from './Icon';
import {warn} from '../icons';

// Format tuner steps in tenths of a decibel, including steps ending in zero.
export function db(step:number|null){return step===null?'Unavailable':step===590?'Tuner AGC':(step/10).toFixed(1)+' dB'}
// Translate policy outcomes without implying the tuner has already changed.
const reasons={hold:'Hold gain',quiet:'Quiet channel',noisy:'High noise',loud:'Loud signal',severe:'Severe overload'};
// Read one current or retained signal observation.
type Shadow=NonNullable<Info['receiver']['decoder']['shadow']>;
// Keep radio controls separate from the sample statistics they affect.
export function Receiver({reading,stale,locked}:{reading:Reading;stale:boolean;locked:boolean}){
  // Read the settings and the measurements from the same snapshot.
  const rx=reading.info.receiver,saved=reading.info.saved_gain;
  // The controller adjusts the actual gain without changing the requested step.
  const current={gain_tenth_db:rx.requested_tenth_db,shadow_enabled:rx.shadow_enabled,automatic_enabled:rx.automatic_enabled};
  // Verify the requested mode and step independently of the actual radio reading.
  function matches(a:typeof current,b:Info['saved_gain']){
    return a.gain_tenth_db===b?.gain_tenth_db&&a.shadow_enabled===b.shadow_enabled&&a.automatic_enabled===b.automatic_enabled;
  }
  // Compare the draft with the saved startup settings.
  const form=useSettings(current,matches(current,saved),locked);
  // Read all fields from the same draft during submission.
  const v=form.value;
  // A saved preference can belong to another tuner or precede attachment.
  const listed=rx.gains_tenth_db.includes(v.gain_tenth_db);
  // An unconfirmed gain during streaming is a transition, not a disconnected tuner.
  const adjusting=rx.state==='streaming'&&rx.gain_tenth_db===null;
  // Offer the three valid combinations of monitoring and automatic control.
  const modes=[['automatic','Automatic',true,true],['shadow','Fixed with monitoring',true,false],['fixed','Fixed',false,false]] as const;
  return <div class="cols">
    <form onSubmit={e=>{e.preventDefault();void form.save(()=>saveSettings('/api/gain',v,d=>{
      // A configuration can be saved while the radio is still starting.
      const r=d.receiver;
      return r.requested_tenth_db===v.gain_tenth_db&&r.shadow_enabled===v.shadow_enabled&&
        r.automatic_enabled===v.automatic_enabled&&matches(v,d.saved_gain);
    }))}}><fieldset disabled={form.disabled}>
      <div class="pair"><h2>Receiver gain</h2><strong>{adjusting?'Adjusting…':db(rx.gain_tenth_db)}</strong></div>
      <GainScale rx={rx}/>
      {rx.shadow_enabled&&<Advice rx={rx} stale={stale} selected={v.gain_tenth_db===rx.decoder.shadow?.recommended_tenth_db&&!v.automatic_enabled&&v.shadow_enabled}
        select={step=>form.edit({gain_tenth_db:step,shadow_enabled:true,automatic_enabled:false})}/>}
      <fieldset class="modes"><legend>Gain mode</legend>{modes.map(([key,name,shadow,automatic])=><label key={key}>
        <input type="radio" name="mode" value={key} checked={v.automatic_enabled===automatic&&(automatic||v.shadow_enabled===shadow)}
          disabled={automatic&&!rx.automatic_enabled&&!rx.automatic_available}
          // Retain the manual preference while automatic gain chooses its own starting step.
          onChange={()=>form.edit({...v,shadow_enabled:shadow,automatic_enabled:automatic})}/>{name}</label>)}</fieldset>
      {!v.automatic_enabled&&<label>Fixed gain<select name="gain" disabled={!rx.gains_tenth_db.length} value={v.gain_tenth_db} onChange={e=>form.edit({...v,gain_tenth_db:Number(e.currentTarget.value)})}>
        {!listed&&<option value={v.gain_tenth_db} disabled>{db(v.gain_tenth_db)} (requested)</option>}
        {rx.gains_tenth_db.map(g=><option key={g} value={g}>{db(g)}</option>)}
      </select></label>}
      {!v.shadow_enabled&&<p>Fixed mode disables signal measurements and live message rates.</p>}
      {!rx.automatic_available&&!rx.automatic_enabled&&<p>Automatic gain requires a supported tuner and an active decoder.</p>}
      {!v.automatic_enabled&&!listed&&rx.gains_tenth_db.length>0&&<p>The tuner uses the nearest available gain.</p>}
      {form.actions}
      {rx.automatic&&<details><summary>Automatic gain activity</summary><Rows values={{
        'Last change':rx.automatic.last_reason==='hold'?'None':reasons[rx.automatic.last_reason],
        'Last interruption':rx.automatic.last_pause_ms?rx.automatic.last_pause_ms+' ms':null,
        Increases:rx.automatic.increases.toLocaleString(),Decreases:rx.automatic.decreases.toLocaleString()}}/></details>}
    </fieldset></form>
    <div><LiveTrend reading={reading} stale={stale}/>
      {rx.shadow_enabled&&<Strength key={rx.streams} rx={rx} stale={stale}/>}</div>
  </div>;
}

// Explain the current observation. Only monitored fixed gain needs a user decision.
function Advice({rx,stale,selected,select}:{rx:Info['receiver'];stale:boolean;selected:boolean;select:(step:number)=>void}){
  // Recommendations require continuous monitored samples and a current reading.
  const s=stale?null:rx.decoder.shadow,step=s?.recommended_tenth_db;
  if(!s)return <div class="advice"><p>{stale?'Gain advice requires current readings.':'Waiting for continuous samples.'}</p></div>;
  // Both conditions mean that signals exceed the loud limit.
  const loud=s.reason==='loud'||s.reason==='severe';
  return <div class={loud?'advice pair loud':'advice pair'}><div><strong class="state">{loud&&<Icon i={warn}/>}{reasons[s.reason]}</strong>
    {loud&&<p>{s.loud_windows} loud windows in the last observation. Severe overload starts at 6.</p>}</div>
    {!rx.automatic_enabled&&step!=null&&step!==rx.requested_tenth_db&&rx.gains_tenth_db.includes(step)&&
      <button type="button" disabled={selected} onClick={()=>select(step)}>Select {db(step)}</button>}</div>;
}

// Plot numeric gains against the attached tuner's scale, not the AGC sentinel.
function GainScale({rx}:{rx:Info['receiver']}){
  // The reported manual steps are positive and sorted, even when automatic mode can reach zero.
  const steps=rx.gains_tenth_db.filter(step=>step!==590),max=steps[steps.length-1];
  // Show the active goal, never an unsaved draft.
  const goal=rx.automatic?rx.automatic.target_tenth_db:rx.decoder.shadow?.recommended_tenth_db??null;
  // Leave an unknown gain, a missing ladder and tuner AGC off the scale.
  function place(step:number|null){return max&&step!==null&&step>=0&&step<=max?100*step/max+'%':null}
  // Resolve both markers once for the scale.
  const actual=place(rx.gain_tenth_db),target=place(goal);
  return <div class="gain-chart">
    {max&&<><div class="gain-scale" aria-hidden="true">
      {steps.map(step=><span key={step} style={{left:100*step/max+'%'}}/>)}
      {actual!==null&&<em style={{transform:`translateX(${actual})`}}><b/></em>}{target!==null&&<em style={{transform:`translateX(${target})`}}><i/></em>}
    </div><div class="pair ends"><small>0 dB</small><small>{db(max)}</small></div></>}
    <dl class="key"><div><dt><b aria-hidden="true"/>Actual</dt><dd>{db(rx.gain_tenth_db)}</dd></div>
      {goal!==null&&<div><dt><i aria-hidden="true"/>{rx.automatic?'Automatic target':'Recommended'}</dt><dd>{db(goal)}</dd></div>}
      {rx.automatic&&<div><dt>Fixed gain preference</dt><dd>{db(rx.requested_tenth_db)}</dd></div>}</dl>
  </div>;
}

// Retain only display data from this stream. Advice always uses the current poll.
function Strength({rx,stale}:{rx:Info['receiver'];stale:boolean}){
  // Keep an incomplete measurement separate from a valid count of zero.
  const active=rx.state==='streaming'&&rx.decoder.active,live=rx.decoder.shadow;
  // The parent remounts this panel on each new stream or when monitoring resumes.
  const previous=useRef<typeof live>(null);
  useLayoutEffect(()=>{
    if(!active||live)previous.current=active?live:null;
  },[live,active]);
  // Never reuse a reading while the receiver or decoder is stopped.
  const s=active?live??previous.current:null;
  // Label retained data separately from the current observation window.
  const period=s?(live&&!stale?'Last '+s.seconds.toFixed(1)+' s':'Previous reading'):
    rx.state==='streaming'&&rx.decoder.available?'Measuring…':'Unavailable';
  // Compare three mutually exclusive strength buckets over the same interval.
  const total=s?s.weak+s.medium+s.strong:0;
  // State both limits beside the buckets they define.
  const buckets=[['Weak','−25 dBFS or lower',s?.weak],['Moderate','Between the limits',s?.medium],['Strong','−3 dBFS or higher',s?.strong]] as const;
  return <section class="strength"><div class="pair"><h2>Message strength</h2>
    <small>{period}</small></div>
    <div class="split" aria-hidden="true">{buckets.map(([name,,n])=>!!n&&<i key={name} class={name.toLowerCase()} style={{flexGrow:n}}/>)}</div>
    <dl class="key">{buckets.map(([name,limit,n])=><div key={name}><dt><i class={name.toLowerCase()} aria-hidden="true"/><span>{name}<small>{limit}</small></span></dt>
      <dd>{n===undefined?'…':n.toLocaleString()+(total?' ('+Math.round(100*n/total)+'%)':'')}</dd></div>)}</dl>
    {s&&!total&&<p>No messages in this period.</p>}
    <div class="stats">
      <div>Noise floor<b>{s?.noise_dbfs.toFixed(1)??'…'} <small>dBFS</small></b></div>
      <div>Clipped pairs<b>{s?.clip_ppm.toFixed(1)??'…'} <small>ppm</small></b></div>
      <div>Loud windows<b>{s?.loud_windows??'…'}</b></div>
    </div>
    {s&&<Noise s={s}/>}
    <details><summary>Measurement details</summary>
      <Rows values={{'Meter time per block':s?.meter_us==null?null:s.meter_us+' µs','Low-margin DF17 messages last full minute':s?.low_margin_minute??null,
        ...(!rx.automatic&&{'Raise / hold / lower':s?s.up+' / '+(s.intervals-s.up-s.down)+' / '+s.down:null})}}/></details>
  </section>;
}

// Compare unrounded sample counts with the two limits that automatic gain uses.
function noise(s:Pick<Shadow,'noise_low'|'noise_below_high'|'noise_samples'>){
  // Earlier firmware omits these counts.
  const {noise_low:low,noise_below_high:below,noise_samples:samples}=s;
  if(low===undefined||below===undefined||!samples||samples<0)return null;
  // Equality does not cross either limit. Only the firmware reason gives a verdict, because loud signals take priority.
  return [{name:'Samples below the quiet level',share:100*low/samples,limit:5,text:low*100>5*samples?'Above 5%':'Not above 5%'},
    {name:'Samples below the high-noise level',share:100*below/samples,limit:1,text:below*100<samples?'Below 1%':'Not below 1%'}];
}
// Show both noise inputs of the last observation without predicting a gain change.
function Noise({s}:{s:Shadow}){
  // Hide the gauge without a usable denominator.
  const rows=noise(s);
  return rows&&<div class="noise"><h3>Noise in the last observation</h3>{rows.map(({name,share,limit,text})=><div key={name}>
    <div class="pair"><span>{name}</span><strong>{share.toFixed(Math.abs(share-limit)<.5?2:1)}%</strong></div>
    <div class="gauge" aria-hidden="true"><i style={{width:Math.min(100,share*10)+'%'}}/><b style={{left:limit*10+'%'}}/></div>
    <div class="pair ends"><small>{text}</small><small>{share>10?'Beyond 10% scale':'Scale to 10%'}</small></div></div>)}</div>;
}

// Show one headline reading with its period or source. A missing value is not zero.
export function Stat({label,value,unit,note}:{label:string;value:string|number|null|undefined;unit?:string;note?:string}){
  return <div>{label}{value==null?<b class="missing">Unavailable</b>:<b>{value}{unit&&<small> {unit}</small>}</b>}{note}</div>;
}
// Name each nonzero count. Counts since restart do not describe the current state.
export function counts(list:[number|null|undefined,string][],none='No faults since restart'){
  // Keep the names separate, because one event can advance several counters.
  const found=list.filter(([n])=>n).map(([n,name])=>name+' '+n!.toLocaleString());
  return found.length?'Since restart: '+found.join(', '):none;
}
// Render labeled readings without treating unavailable values as zero.
export function Rows({values}:{values:Record<string,string|number|null>}){
  return <dl>{Object.entries(values).map(([name,value])=><div class="row" key={name}><dt>{name}</dt><dd>{value??'Unavailable'}</dd></div>)}</dl>;
}
