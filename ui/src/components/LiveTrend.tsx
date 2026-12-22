import {TREND_SPAN,type Reading} from '../api';

// Draw the last two minutes of message rates for antenna and gain adjustment.
export function LiveTrend({reading,stale}:{reading:Reading;stale:boolean}){
  // Measure elapsed time from the displayed reading, so a paused chart stays still.
  const {trend,receivedAt,info}=reading,rx=info.receiver;
  // Exclude line breaks from the scale.
  const rates=trend.flatMap(p=>p.rate===null?[]:[p.rate]);
  // Name the condition that prevents measurement.
  const reason=!rx.shadow_enabled?'Fixed mode disables live message rates.':'Waiting for continuous samples.';
  if(!rates.length)return <section class="trend"><h2>Live trend</h2><div class="empty"><p>{reason}</p></div></section>;
  // Zoom to the observed range, because small changes matter during adjustment.
  const min=Math.min(...rates),max=Math.max(...rates),pad=Math.max((max-min)*.1,max*.05,.5);
  // Rates cannot be negative.
  const low=Math.max(0,min-pad),high=max+pad;
  // Start a new segment after every break. A zero-length segment draws a point.
  let path='',open=false;
  for(const {at,rate} of trend){
    if(rate===null){open=false;continue}
    // Place the displayed reading at the right edge.
    const x=(100-(receivedAt-at)*100/TREND_SPAN).toFixed(2),y=(40-(rate-low)*40/(high-low)).toFixed(2);
    path+=open?'L'+x+' '+y:'M'+x+' '+y+'h0';open=true;
  }
  return <section class="trend"><div class="pair"><h2>Live trend</h2><small>{info.receiver.decoder.traffic?info.receiver.decoder.traffic.seconds.toFixed(0)+'-second average':'No current rate'}</small></div>
    <p>{min.toFixed(1)} to {max.toFixed(1)} messages/s</p>
    <div class="chart"><div class="axis"><small>{high.toFixed(1)}</small><small>{low.toFixed(1)}</small></div>
      <svg class="line" viewBox="0 0 100 40" preserveAspectRatio="none" role="img" aria-label={'Messages per second over the last two minutes: '+min.toFixed(1)+' minimum, '+max.toFixed(1)+' maximum'}><path d={path}/></svg></div>
    <div class="pair ends"><small>2 min earlier</small><small>{stale?'Last reading':'Now'}</small></div>
  </section>;
}
