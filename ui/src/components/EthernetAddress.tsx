import {useState} from 'preact/hooks';
import {saveSettings,type Info} from '../api';
import {useSettings} from './Settings';

// Keep live status out of draft comparisons.
type Address=Pick<NonNullable<Info['ethernet']>,'dhcp'|'ip'|'netmask'|'gateway'>;
// Use the same field order for rendering and error focus.
const labels={ip:'IP address',netmask:'Subnet mask',gateway:'Gateway (optional)'};
// Accept only four canonical decimal octets, without trimming pasted input.
function ipv4(text:string){
  // Use unsigned arithmetic for masks and addresses above 127.255.255.255.
  const parts=text.split('.');
  return parts.length===4&&parts.every(n=>/^(0|[1-9][0-9]{0,2})$/.test(n)&&Number(n)<=255)
    ?parts.reduce((value,n)=>value*256+Number(n),0):0;
}
// Match the firmware's usable-host and optional gateway rules.
function validate(v:Address){
  // A valid inverse mask has two or more low bits set and no gaps.
  const ip=ipv4(v.ip),gateway=ipv4(v.gateway),mask=ipv4(v.netmask),hosts=~mask>>>0;
  // Skip subnet checks until the user has supplied a mask.
  const valid=mask!==0&&hosts>=3&&(hosts&(hosts+1))===0;
  // Network and broadcast addresses cannot be assigned to either host.
  function usable(address:number){
    // Restrict the first octet to unicast, excluding loopback.
    const first=address>>>24;
    return first>0&&first!==127&&first<224&&(!valid||((address&hosts)!==0&&(address&hosts)!==hosts));
  }
  return {
    ip:!usable(ip)&&'Enter a usable IPv4 host address without leading zeros.',
    netmask:!valid&&'Enter a contiguous mask from 128.0.0.0 to 255.255.255.252.',
    gateway:!!v.gateway&&(!usable(gateway)||ip===gateway||(valid&&!!((ip^gateway)&mask)))&&'Enter a different host on this subnet or leave the gateway blank.'
  };
}
// Save only for the next Ethernet boot, even when editing from the setup hotspot.
export function EthernetAddress({info,locked}:{info:Info;locked:boolean}){
  // Only callers with Ethernet capability mount this form.
  const {dhcp,ip,netmask,gateway,pending,error}=info.ethernet!;
  // A damaged record can be replaced explicitly with the displayed DHCP default.
  const form=useSettings({dhcp,ip,netmask,gateway},!error,locked||!!info.stage||!!info.roaming?.active);
  // Reveal errors only after blur or submission.
  const [checked,check]=useState<Partial<Record<keyof typeof labels,boolean>>>({});
  // Recheck dependent fields when the subnet changes.
  const v=form.value,errors=validate(v),keys=Object.keys(labels) as (keyof typeof labels)[];
  return <section><h2>Ethernet address</h2>
    {info.setup_override&&info.transport==='ethernet'&&<p>Temporary DHCP is active until restart.</p>}
    {error&&<p role="alert">{error}</p>}
    <p>Next Ethernet startup: {dhcp?'DHCP':ip}.{pending&&' Restart to apply.'}</p>
    {info.transport==='wifi'&&<p>Connect Ethernet and restart to use it.</p>}
    <details><summary>Change address</summary>
      <form onSubmit={e=>{
        e.preventDefault();
        // Focus the first error without shortening or correcting the submitted value.
        const invalid=!v.dhcp&&keys.find(k=>errors[k]);
        if(invalid){check({ip:true,netmask:true,gateway:true});e.currentTarget.querySelector<HTMLInputElement>('input[name='+invalid+']')?.focus();return}
        // Never include a previous fixed tuple in a DHCP request.
        const ethernet=v.dhcp?{dhcp:true}:v;
        void form.save(()=>saveSettings('/api/settings',{ethernet},d=>{
          // Verify the saved record, not the live IP.
          const saved=d.ethernet;
          return !!saved&&saved.dhcp===v.dhcp&&keys.every(k=>saved[k]===(v.dhcp?'':v[k]));
        },false));
      }}><fieldset disabled={form.disabled}>
        <fieldset class="modes"><legend>Method</legend>
          {[true,false].map(mode=><label key={String(mode)}><input type="radio" name="dhcp" checked={v.dhcp===mode}
            onChange={()=>{check({});form.edit(mode?{dhcp:true,ip:'',netmask:'',gateway:''}:{dhcp:false,ip,netmask,gateway})}}/>{mode?'DHCP':'Fixed address'}</label>)}
        </fieldset>
        {!v.dhcp&&<div class="fields">{keys.map(k=>{
          // Associate each visible error with its own field.
          const problem=checked[k]&&errors[k];
          return <label key={k}>{labels[k]}<input name={k} inputMode="decimal" value={v[k]} aria-invalid={!!problem}
            aria-describedby={problem?k+'-error':undefined}
            onBlur={e=>{
              // Avoid moving Save or Discard between pointer down and click.
              if(!(e.relatedTarget instanceof HTMLButtonElement))check(old=>({...old,[k]:true}));
            }}
            onInput={e=>form.edit({...v,[k]:e.currentTarget.value})}/>
            {problem&&<small id={k+'-error'} role="alert">{problem}</small>}</label>;
        })}</div>}
        {form.actions}
      </fieldset></form>
    </details>
  </section>;
}
