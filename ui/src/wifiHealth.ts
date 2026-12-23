import type {Info} from './api';

// Pair each concern with a state name and text so its meaning does not depend on colour.
export type Concern={tone:'warn'|'bad';state:string;text:string};

// Require a minute of probes and some replies before interpreting misses.
function gatewayConcern(health:NonNullable<Info['wifi_health']>,feed:Info['beast']):string|null{
  if(health.probes<12||!health.replies)return null;
  if((health.latency_ms??0)<50&&(health.loss_pct??0)<5)return null;
  // A slow socket alone cannot identify the wireless link as the cause.
  if(feed?.enabled&&(feed.delay_ms??0)>=250)return 'Gateway and Beast delays may indicate congestion. Check channel utilization.';
  return 'Gateway replies were slow or missing. Check the local network.';
}

// Report recent evidence, not lifetime counters or a single weak signal sample. List the largest effect first.
export function wifiConcerns(d:Info):Concern[]{
  // The network stage explains a missing link or address.
  if(d.transport!=='wifi'||d.stage||!d.ip)return [];
  // Collect every condition, because several can apply together.
  const issues:Concern[]=[];
  // Only the current lease contributes gateway and signal readings.
  const health=d.wifi_health;
  if(health?.weak)issues.push({tone:'warn',state:'Weak signal',text:'The Wi-Fi signal stayed below -75 dBm. Check access point coverage.'});
  if(health&&health.disconnects_5m>=3)issues.push({tone:'warn',state:'Repeated disconnects',text:`Wi-Fi disconnected ${health.disconnects_5m} times in the last 5 minutes. Check the access point log.`});
  // Distinguish gateway-only issues from simultaneous output delays.
  const gateway=health?gatewayConcern(health,d.beast):null;
  if(gateway)issues.push({tone:'warn',state:'Slow gateway',text:gateway});
  // A readback failure and an observed mismatch need different explanations.
  const power=d.wifi_power_save;
  if(power?.read_error)issues.push({tone:'warn',state:'Power saving unknown',text:'The receiver could not verify Wi-Fi power saving.'});
  else if(power&&(power.set_error||power.effective!==power.requested))
    issues.push({tone:'warn',state:'Power saving not set',text:'The receiver could not apply the Wi-Fi power setting.'});
  return issues;
}

// Socket acceptance measures the local queue, not arrival at the downstream feeder.
export function beastConcerns(d:Info):Concern[]{
  // Disabled output and staged joins are intentional pauses.
  const feed=d.beast;
  if(!feed?.enabled||d.stage||!d.ip)return [];
  if(feed.expired_5m)return [{tone:'bad',state:'Records expired',text:`Beast records expired in the last 5 minutes: ${feed.expired_5m.toLocaleString()}. Check the network and receiving host.`}];
  if((feed.delay_ms??0)>=250)return [{tone:'warn',state:'Delayed',text:'Beast output stalled for at least 250 ms in the last 5 minutes. Check the receiving host.'}];
  return [];
}
