import {useRef} from 'preact/hooks';
import {saveSettings,type Info} from '../api';
import {useSettings} from './Settings';

// Format tuner steps in tenths of a decibel, including steps ending in zero.
export function db(step:number|null){return step===null?'Unavailable':(step/10).toFixed(1)+' dB'}
// Translate policy outcomes without implying the tuner has already changed.
const reasons={hold:'Hold gain',quiet:'Quiet channel',noisy:'High noise',loud:'Loud signal',severe:'Severe overload'};
// Keep radio controls separate from the sample statistics they affect.
export function Receiver({rx,saved,locked}:{rx:NonNullable<Info['receiver']>;saved:Info['saved_gain'];locked:boolean}){
  // The controller adjusts the actual gain without changing the requested step.
  const current={gain_tenth_db:rx.requested_tenth_db!,shadow_enabled:!!rx.shadow_enabled,automatic_enabled:!!rx.automatic_enabled};
  // Verify the requested mode and step independently of the actual radio reading.
  function matches(a:typeof current,b:Info['saved_gain']){
    return a.gain_tenth_db===b?.gain_tenth_db&&a.shadow_enabled===b.shadow_enabled&&a.automatic_enabled===b.automatic_enabled;
  }
  // Do not offer volatile settings on firmware without persistent gain support.
  const form=useSettings(current,matches(current,saved),locked||saved===undefined);
  // Read all fields from the same draft during submission.
  const v=form.value;
  // Keep the last manual choice separate from the mandatory automatic starting step.
  const fixedStep=useRef(current.gain_tenth_db);
  // Recommendations require continuous monitored samples.
  const s=rx.decoder?.shadow,step=s?.recommended_tenth_db,auto=rx.automatic;
  // Compare three mutually exclusive strength buckets over the same interval.
  const total=s?s.weak+s.medium+s.strong:0;
  return <>
    <form onSubmit={e=>{e.preventDefault();void form.save(()=>saveSettings('/api/gain',v,d=>{
      // A configuration can be saved while the radio is still starting.
      const r=d.receiver;
      return r?.requested_tenth_db===v.gain_tenth_db&&r.shadow_enabled===v.shadow_enabled&&
        r.automatic_enabled===v.automatic_enabled&&matches(v,d.saved_gain);
    }))}}><fieldset disabled={form.disabled}>
      <div class="pair"><h2>Receiver gain</h2><strong>{db(rx.gain_tenth_db)}</strong></div>
      {saved===undefined&&<p>Update the firmware to save gain settings.</p>}
      {!rx.automatic_enabled&&rx.shadow_enabled&&<div class="advice pair">
        {!s?'Waiting for continuous samples.':<><div><strong>{reasons[s.reason]}</strong>
          {step!=null&&<p>Recommended gain: {db(step)}</p>}</div>
          {step!=null&&step!==rx.requested_tenth_db&&rx.gains_tenth_db?.includes(step)&&
            <button type="button" disabled={v.gain_tenth_db===step&&!v.automatic_enabled&&v.shadow_enabled}
              onClick={()=>form.edit({gain_tenth_db:step,shadow_enabled:true,automatic_enabled:false})}>Select {db(step)}</button>}</>}
      </div>}
      <div class="fields"><label>Gain mode<select name="mode" value={v.automatic_enabled?'automatic':v.shadow_enabled?'shadow':'fixed'} onChange={e=>{
        // Automatic operation starts at 36.4 dB with monitoring enabled.
        const mode=e.currentTarget.value;
        if(!v.automatic_enabled)fixedStep.current=v.gain_tenth_db;
        form.edit({gain_tenth_db:mode==='automatic'?364:fixedStep.current,shadow_enabled:mode!=='fixed',automatic_enabled:mode==='automatic'});
      }}><option value="shadow">Fixed with monitoring</option><option value="fixed">Fixed</option>
        {rx.automatic_enabled!==undefined&&<option value="automatic" disabled={!rx.automatic_enabled&&!rx.automatic_available}>Automatic</option>}
      </select></label>
      {!v.automatic_enabled&&<label>Fixed gain<select name="gain" value={v.gain_tenth_db} onChange={e=>form.edit({...v,gain_tenth_db:Number(e.currentTarget.value)})}>
        {(rx.gains_tenth_db??[386,402]).map(g=><option key={g} value={g}>{db(g)}</option>)}
      </select></label>}</div>
      {!v.shadow_enabled&&<p>Fixed mode disables signal measurements and live message rates.</p>}
      {!rx.automatic_available&&!rx.automatic_enabled&&rx.automatic_enabled!==undefined&&<p>Automatic gain requires a connected Blog V3 and an active decoder.</p>}
      {v.automatic_enabled&&<p>Automatic gain starts at 36.4 dB and adjusts between 33.8 and 40.2 dB.</p>}
      {form.actions}
    </fieldset></form>
    {auto&&<section><h2>Automatic gain</h2><Rows values={{Phase:auto.phase,'Stable gain':db(auto.stable_tenth_db),'Target gain':db(auto.target_tenth_db),Trials:auto.trials,Reversions:auto.reversions,'Last interruption':auto.last_pause_ms?auto.last_pause_ms+' ms':null}}/></section>}
    {s&&<section><div class="pair"><h2>Message strength</h2><small>Last {s.seconds.toFixed(1)} s</small></div>
      {([['Weak',s.weak],['Moderate',s.medium],['Strong',s.strong]] as const).map(([name,n])=><div class="bucket" key={name}>
        <span>{name}</span><span class="bar"><i style={{width:(total?100*n/total:0)+'%'}}/></span><strong>{n.toLocaleString()}{total?' · '+Math.round(100*n/total)+'%':''}</strong></div>)}
      <div class="stats"><div>Noise floor<b>{s.noise_dbfs.toFixed(1)} <small>dBFS</small></b></div><div>Clipped pairs<b>{s.clip_ppm.toFixed(1)} <small>ppm</small></b></div><div>Loud windows<b>{s.loud_windows}</b></div></div>
      <details><summary>Measurement details</summary><p>Weak: at most −25 dBFS. Strong: at least −3 dBFS.</p>
      <Rows values={{'Meter time per block':s.meter_us===null?null:s.meter_us+' µs','Low-margin DF17 messages last full minute':s.low_margin_minute??null,
        ...(!auto&&{'Raise / hold / lower':s.up+' / '+(s.intervals-s.up-s.down)+' / '+s.down})}}/></details></section>}
  </>;
}

// Render labeled readings without treating unavailable values as zero.
export function Rows({values}:{values:Record<string,string|number|null>}){
  return <dl>{Object.entries(values).map(([name,value])=><div class="row" key={name}><dt>{name}</dt><dd>{value??'Unavailable'}</dd></div>)}</dl>;
}
