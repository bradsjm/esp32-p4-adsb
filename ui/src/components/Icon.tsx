// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: AGPL-3.0-or-later
/* One inlined sprite icon, drawn from the markup in icons.ts. */
import type { JSX } from 'preact';

/* An icon on a 0 0 24 24 box. spin adds the turning loader animation. */
export function Icon({ i, spin }: { i: string; spin?: boolean }): JSX.Element {
  return <svg class={spin ? 'ic spin' : 'ic'} viewBox="0 0 24 24" aria-hidden="true" dangerouslySetInnerHTML={{ __html: i }} />;
}
