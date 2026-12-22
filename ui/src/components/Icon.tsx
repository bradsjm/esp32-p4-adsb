/* One inlined sprite icon, drawn from the markup in icons.ts. */
import type { JSX } from 'preact';

/* An icon on a 0 0 24 24 box. */
export function Icon({ i }: { i: string }): JSX.Element {
  return <svg class="ic" viewBox="0 0 24 24" aria-hidden="true" dangerouslySetInnerHTML={{ __html: i }} />;
}
