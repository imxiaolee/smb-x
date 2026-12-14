import { child, parent, type Entry, type Location } from './core';

export interface DropTarget {
    location: Location;
    entry?: Entry;
    busy: boolean;
}
export function dropDestination(target: DropTarget): Location | null {
    if (target.busy || target.entry?.isLink) return null;
    return target.entry?.isDir ? child(target.location, target.entry.name) : { ...target.location };
}
type NativeDrop = { type: 'leave' } | {
    type: 'enter' | 'over' | 'drop';
    position: { x: number; y: number };
    paths?: string[];
};
export function nativeDropScale(userAgent: string, devicePixelRatio: number): number {
    // In the locked Wry 0.55.1, AppKit drag positions are already logical
    // points. Windows reports physical pixels. Dividing Mac positions again
    // on Retina screens maps a right-pane drop into the left pane.
    return /Macintosh|Mac OS X/.test(userAgent) ? 1 : devicePixelRatio || 1;
}
export function handleNativeDrop<T extends DropTarget>(event: NativeDrop, scale: number, handlers: {
    clear: () => void;
    target: (x: number, y: number) => T | null;
    highlight: (target: T) => void;
    transfer: (sources: Location[], destination: Location) => void;
}) {
    handlers.clear();
    if (event.type === 'leave') return;
    // Convert the platform's native coordinates to CSS pixels for hit testing.
    const target = handlers.target(event.position.x / scale, event.position.y / scale);
    const destination = target && dropDestination(target);
    if (!target || !destination) return;
    if (event.type !== 'drop') {
        handlers.highlight(target);
        return;
    }
    const sources = [...new Set(event.paths || [])].filter(path => path.length > 0).map(path => ({ connection: null, path }));
    if (!sources.length) return;
    handlers.transfer(sources, destination);
    return target;
}

export function edgeScroll(y: number, top: number, bottom: number) {
    const band = Math.min(36, (bottom - top) / 4);
    if (band <= 0 || y < top || y > bottom) return 0;
    const edge = Math.min(y - top, bottom - y);
    if (edge >= band) return 0;
    return (y - top < bottom - y ? -1 : 1) * Math.ceil(16 * (1 - edge / band));
}

// A drive or share root has no parent that the pane can navigate to.
export function dragParent(location: Location) {
    const up = parent(location);
    const key = (path: string) => path.replace(/\\/g, '/').replace(/\/+$/, '');
    return key(location.path) === key(up.path) ? null : up;
}

// A toolbar button or return row can survive a directory change. Rearm it
// only after the pointer leaves, even if it moves within the same control.
export class DragHover {
    private key = '';
    private since = 0;
    private fired = false;

    ready(key: string, now: number) {
        if (key !== this.key) {
            this.key = key;
            this.since = now;
            this.fired = false;
        }
        if (!key || this.fired || now - this.since < 700) return false;
        this.fired = true;
        return true;
    }
}
