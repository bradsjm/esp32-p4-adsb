import type {Info} from './api';

// Pair each concern with text so its meaning does not depend on colour.
type Concern={tone:'warn'|'bad';text:string};

// Require a minute of probes and some replies before interpreting misses.
function gatewayConcern(health:NonNullable<Info['wifi_health']>,feed:Info['beast']):string|null{
  if(health.probes<12||!health.replies)return null;
  if((health.latency_ms??0)<50&&(health.loss_pct??0)<5)return null;
  // A slow socket alone cannot identify the wireless link as the cause.
  if(feed?.enabled&&(feed.delay_ms??0)>=250)return 'Gateway and Beast delays may indicate congestion. Check channel utilization.';
  return 'Gateway replies were slow or missing. Check the local network.';
}

// Report recent evidence, not lifetime counters or a single weak signal sample.
export function wifiConcerns(d:Info):Concern[]{
  if(d.transport!=='wifi'||d.stage)return [];
  if(!d.ip)return d.ap&&d.configured?[{tone:'warn',text:`Wi-Fi is offline. Join ${d.hotspot} to check the settings.`}]:[];
  // Keep the current power setting independent of availability of recent samples.
  const issues:Concern[]=[];
  // A readback failure and an observed mismatch need different explanations.
  const power=d.wifi_power_save;
  if(power?.read_error)issues.push({tone:'warn',text:'The receiver could not verify Wi-Fi power saving.'});
  else if(power&&(power.set_error||power.effective!==power.requested))
    issues.push({tone:'warn',text:'The receiver could not apply the Wi-Fi power setting.'});
  // Only the current lease contributes gateway and signal readings.
  const health=d.wifi_health;
  if(!health)return issues;
  if(health.weak)issues.push({tone:'warn',text:'Weak signal. Check access point coverage.'});
  if(health.disconnects_5m>=3)issues.push({tone:'warn',text:'Repeated Wi-Fi disconnects in the last 5 minutes. Check the access point log.'});
  // Distinguish gateway-only issues from simultaneous output delays.
  const gateway=gatewayConcern(health,d.beast);
  if(gateway)issues.push({tone:'warn',text:gateway});
  return issues;
}

// Socket acceptance measures the local queue, not arrival at the downstream feeder.
export function beastConcerns(d:Info):Concern[]{
  // Disabled output and staged joins are intentional pauses.
  const feed=d.beast;
  if(!feed?.enabled||d.stage||!d.ip)return [];
  if(feed.expired_5m)return [{tone:'bad',text:'Beast records expired in the last 5 minutes. Check the network and receiving host.'}];
  if((feed.delay_ms??0)>=250)return [{tone:'warn',text:'Beast output stalled for at least 250 ms in the last 5 minutes. Check the receiving host.'}];
  return [];
}
