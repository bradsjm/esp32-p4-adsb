import {useLayoutEffect,useRef} from 'preact/hooks';
import {saveSettings,type Info} from '../api';
import {useSettings} from './Settings';

// Format tuner steps in tenths of a decibel, including steps ending in zero.
export function db(step:number|null){return step===null?'Unavailable':step===590?'Tuner AGC':(step/10).toFixed(1)+' dB'}
// Translate policy outcomes without implying the tuner has already changed.
const reasons={hold:'Hold gain',quiet:'Quiet channel',noisy:'High noise',loud:'Loud signal',severe:'Severe overload'};
// Keep radio controls separate from the sample statistics they affect.
export function Receiver({rx,saved,locked}:{rx:Info['receiver'];saved:Info['saved_gain'];locked:boolean}){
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
  // Recommendations require continuous monitored samples.
  const s=rx.decoder.shadow,step=s?.recommended_tenth_db,auto=rx.automatic;
  // An unconfirmed gain during streaming is a transition, not a disconnected tuner.
  const adjusting=rx.state==='streaming'&&rx.gain_tenth_db===null;
  return <>
    <form onSubmit={e=>{e.preventDefault();void form.save(()=>saveSettings('/api/gain',v,d=>{
      // A configuration can be saved while the radio is still starting.
      const r=d.receiver;
      return r.requested_tenth_db===v.gain_tenth_db&&r.shadow_enabled===v.shadow_enabled&&
        r.automatic_enabled===v.automatic_enabled&&matches(v,d.saved_gain);
    }))}}><fieldset disabled={form.disabled}>
      <div class="pair"><h2>Receiver gain</h2><strong>{adjusting?'Adjusting…':db(rx.gain_tenth_db)}</strong></div>
      {!rx.automatic_enabled&&rx.shadow_enabled&&<div class="advice pair">
        {!s?'Waiting for continuous samples.':<><div><strong>{reasons[s.reason]}</strong>
          {step!=null&&<p>Recommended gain: {db(step)}</p>}</div>
          {step!=null&&step!==rx.requested_tenth_db&&rx.gains_tenth_db.includes(step)&&
            <button type="button" disabled={v.gain_tenth_db===step&&!v.automatic_enabled&&v.shadow_enabled}
              onClick={()=>form.edit({gain_tenth_db:step,shadow_enabled:true,automatic_enabled:false})}>Select {db(step)}</button>}</>}
      </div>}
      <div class="fields"><label>Gain mode<select name="mode" value={v.automatic_enabled?'automatic':v.shadow_enabled?'shadow':'fixed'} onChange={e=>{
        // Retain the manual preference while automatic gain chooses its own starting step.
        const mode=e.currentTarget.value;
        form.edit({...v,shadow_enabled:mode!=='fixed',automatic_enabled:mode==='automatic'});
      }}><option value="shadow">Fixed with monitoring</option><option value="fixed">Fixed</option>
        <option value="automatic" disabled={!rx.automatic_enabled&&!rx.automatic_available}>Automatic</option>
      </select></label>
      {!v.automatic_enabled&&<label>Fixed gain<select name="gain" disabled={!rx.gains_tenth_db.length} value={v.gain_tenth_db} onChange={e=>form.edit({...v,gain_tenth_db:Number(e.currentTarget.value)})}>
        {!listed&&<option value={v.gain_tenth_db} disabled>{db(v.gain_tenth_db)} (requested)</option>}
        {rx.gains_tenth_db.map(g=><option key={g} value={g}>{db(g)}</option>)}
      </select></label>}</div>
      {!v.shadow_enabled&&<p>Fixed mode disables signal measurements and live message rates.</p>}
      {!rx.automatic_available&&!rx.automatic_enabled&&<p>Automatic gain requires a supported tuner and an active decoder.</p>}
      {!v.automatic_enabled&&!listed&&rx.gains_tenth_db.length>0&&<p>The tuner uses the nearest available gain.</p>}
      {form.actions}
    </fieldset></form>
    {auto&&<AutomaticGain steps={rx.gains_tenth_db} auto={auto}/>}
    {rx.shadow_enabled&&<Strength key={rx.streams} rx={rx}/>}
  </>;
}

// Plot numeric targets against the attached tuner's scale, not the AGC sentinel.
function AutomaticGain({steps,auto}:{steps:number[];auto:NonNullable<Info['receiver']['automatic']>}){
  // The reported manual steps are positive and sorted, even when automatic mode can reach zero.
  const max=steps[steps.length-1];
  // A tuner in AGC mode has no fixed decibel target.
  const target=auto.target_tenth_db;
  // Keep a missing ladder or a nonnumeric target off the scale.
  const position=max&&target>=0&&target<=max?100*target/max:null;
  return <section class="gain-chart">
    <h2>Automatic gain</h2>
    <div class="pair metric"><span>Target gain</span><strong>{db(target)}</strong></div>
    <div class="gain-scale" aria-hidden="true">
      {position!==null&&<i style={{width:position+'%'}}/>}
      {steps.map(step=><span key={step} class={position!==null&&step<=target?'filled':''} style={{left:100*step/max+'%'}}/>)}
      {position!==null&&<b style={{left:position+'%'}}/>}
    </div>
    <div class="pair"><small>0 dB</small><small>{db(max??null)}</small></div>
    <div class="pair metric"><span>Increases <strong>{auto.increases}</strong></span><span>Decreases <strong>{auto.decreases}</strong></span></div>
    <div class="bar" aria-hidden="true">
      {auto.increases>0&&<i style={{flex:auto.increases}}/>}
      {auto.decreases>0&&<i class="decreases" style={{flex:auto.decreases}}/>}
    </div>
    <div class="gain-last">
      <div><small>Last change</small><strong>{auto.last_reason==='hold'?'None':reasons[auto.last_reason]}</strong></div>
      <div><small>Last interruption</small><strong>{auto.last_pause_ms?auto.last_pause_ms+' ms':'Unavailable'}</strong></div>
    </div>
  </section>;
}

// Retain only display data from this stream. Advice always uses the current poll.
function Strength({rx}:{rx:Info['receiver']}){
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
  const period=s?(live?'Last '+s.seconds.toFixed(1)+' s':'Previous reading'):
    rx.state==='streaming'&&rx.decoder.available?'Measuring…':'Unavailable';
  // Compare three mutually exclusive strength buckets over the same interval.
  const total=s?s.weak+s.medium+s.strong:0;
  return <section class="strength"><div class="pair"><h2>Message strength</h2>
    <small>{period}</small></div>
    {([['Weak',s?.weak],['Moderate',s?.medium],['Strong',s?.strong]] as const).map(([name,n])=>{
      // Use an empty track until the first complete interval.
      const share=total&&n!==undefined?100*n/total:0;
      return <div class="bucket" key={name}><span>{name}</span><span class="bar"><i style={{width:share+'%'}}/></span>
        <strong>{n===undefined?'…':n.toLocaleString()+(total?' · '+Math.round(share)+'%':'')}</strong></div>;
    })}
    <div class="stats">
      <div>Noise floor<b>{s?.noise_dbfs.toFixed(1)??'…'} <small>dBFS</small></b></div>
      <div>Clipped pairs<b>{s?.clip_ppm.toFixed(1)??'…'} <small>ppm</small></b></div>
      <div>Loud windows<b>{s?.loud_windows??'…'}</b></div>
    </div>
    <details><summary>Measurement details</summary><p>Weak: at most −25 dBFS. Strong: at least −3 dBFS.</p>
      <Rows values={{'Meter time per block':s?.meter_us==null?null:s.meter_us+' µs','Low-margin DF17 messages last full minute':s?.low_margin_minute??null,
        ...(!rx.automatic&&{'Raise / hold / lower':s?s.up+' / '+(s.intervals-s.up-s.down)+' / '+s.down:null})}}/></details>
  </section>;
}

// Render labeled readings without treating unavailable values as zero.
export function Rows({values}:{values:Record<string,string|number|null>}){
  return <dl>{Object.entries(values).map(([name,value])=><div class="row" key={name}><dt>{name}</dt><dd>{value??'Unavailable'}</dd></div>)}</dl>;
}
