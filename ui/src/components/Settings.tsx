import {useEffect,useState} from 'preact/hooks';
import {busy,offline} from '../api';

// Follow live settings until an edit. Each mounted form owns its own draft.
export function useSettings<T>(current:T,stored:boolean,locked:boolean){
  // Compare only small, consistently ordered form values, never measurements.
  const key=JSON.stringify(current);
  // Remember the starting value to detect conflicting edits by another client.
  const [draft,setDraft]=useState<{base:string;value:T}|null>(null);
  // Keep failures local and editable, including a write that succeeded only in RAM.
  const [error,fail]=useState('');
  // Associate confirmation with the exact value we verified.
  const [confirmed,confirm]=useState('');
  // Distinguish the submitting form from other forms locked by the same operation.
  const [saving,setSaving]=useState(false);
  // Never send a second request while a write or a network transition is pending.
  const disabled=locked||busy.value||offline.value;
  // Show the latest snapshot after discard or a successful readback.
  const value=draft?draft.value:current;
  // A partial write can leave identical live values without a matching saved copy.
  const changed=!!draft||!stored||!!error;
  // Warn only when leaving the app would lose local work.
  useEffect(()=>{
    if(!draft)return;
    // Ask the browser for its standard unsaved-change confirmation.
    function warn(e:BeforeUnloadEvent){e.preventDefault();e.returnValue=true}
    window.addEventListener('beforeunload',warn);
    return ()=>window.removeEventListener('beforeunload',warn);
  },[!!draft]);
  // Undoing the last change also releases the draft.
  function edit(next:T){
    fail('');confirm('');
    setDraft(JSON.stringify(next)===key?null:{base:draft?.base??key,value:next});
  }
  // Keep the draft on any rejection or failed verification.
  async function save(send:()=>Promise<void>){
    if(disabled||!changed)return;
    setSaving(true);fail('');confirm('');
    try{await send();setDraft(null);confirm(JSON.stringify(value))}
    catch(e){fail(e instanceof Error&&e.name==='Error'?e.message:'Could not confirm the save. Check the connection and try again.')}
    finally{setSaving(false)}
  }
  // Show only one action that changes the receiver.
  const actions=<><footer class="save">
    <button type="submit" class="primary" disabled={disabled||!changed}>{saving?'Saving…':'Save'}</button>
    {draft&&!saving&&<button type="button" onClick={e=>{
      // The restored radio is checked only after the next render.
      const form=e.currentTarget.form;
      edit(current);
      requestAnimationFrame(()=>(form?.querySelector<HTMLElement>('input[type=radio]:checked:enabled')??
        form?.querySelector<HTMLElement>('input:enabled,select:enabled'))?.focus());
    }}>Discard</button>}
    <span role="status" class={changed?'':'ok'}>{saving||error?'':draft&&draft.base!==key?'Changed elsewhere':draft?'Unsaved changes':!stored?'Not saved':confirmed===key?'Saved':''}</span>
  </footer>{error&&<p role="alert">{error}</p>}</>;
  return {value,edit,disabled,save,actions};
}
