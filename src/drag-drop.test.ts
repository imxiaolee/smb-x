import { describe, expect, it, vi } from 'vitest';
import { affectedBy, conflictActions, conflictDecision, type Task } from "./core";
import { DragHover, dragParent, edgeScroll, dropDestination, handleNativeDrop, nativeDropScale, type DropTarget } from './drag-drop';

const location = { connection: 'nas', path: '/共享资料' };
const folder = { name: '子目录', isDir: true, isLink: false, size: 0, modified: null };
function fixture(target: DropTarget | null = { location, busy: false }) {
  return { clear: vi.fn(), target: vi.fn((_x: number, _y: number) => target), highlight: vi.fn(), transfer: vi.fn() };
}
describe('native file drops', () => {
  it.each([
    ['Macintosh', 1], ['Macintosh', 2],
    ['Windows NT 10.0', 1], ['Windows NT 10.0', 1.25],
    ['Windows NT 10.0', 1.5], ['Windows NT 10.0', 2],
  ])('hits the intended local pane, remote pane and subfolder on %s at %s scale', (platform, ratio) => {
    const local = { connection: null, path: '/Users/me/Downloads' };
    const handlers = fixture();
    handlers.target.mockImplementation((x, y) => {
      if (x < 0 || x >= 1100 || y < 140 || y >= 640) return null;
      return { location: x < 550 ? local : location, busy: false, entry: y < 228 ? folder : undefined };
    });
    // AppKit uses logical points even on Retina; WebView2 uses physical pixels.
    const nativeScale = platform === 'Macintosh' ? 1 : ratio;
    const scale = nativeDropScale(platform, ratio);
    for (const [x, y, destination] of [
      [300, 350, local], [850, 350, location],
      [850, 214, { connection: 'nas', path: '/共享资料/子目录' }],
    ] as const) {
      const position = { x: x * nativeScale, y: y * nativeScale };
      handleNativeDrop({ type: 'over', position }, scale, handlers);
      expect(handlers.highlight).toHaveBeenLastCalledWith(expect.objectContaining({ location: x < 550 ? local : location }));
      handleNativeDrop({ type: 'drop', position, paths: ['/Users/me/照片.png'] }, scale, handlers);
      expect(handlers.target).toHaveBeenLastCalledWith(x, y);
      expect(handlers.transfer).toHaveBeenLastCalledWith([{ connection: null, path: '/Users/me/照片.png' }], destination);
    }
    expect(handlers.transfer).toHaveBeenCalledTimes(3);
  });

  it.each(['/Users/me/照片 #1.png', 'C:\\Users\\me\\照片 #1.png'])('queues an external path as a local copy source: %s', path => {
    const handlers = fixture();
    handleNativeDrop({ type: 'drop', position: { x: 600, y: 400 }, paths: [path] }, 2, handlers);
    expect(handlers.target).toHaveBeenCalledWith(300, 200);
    expect(handlers.transfer).toHaveBeenCalledExactlyOnceWith([{ connection: null, path }], location);
    expect(handlers.highlight).not.toHaveBeenCalled();
  });
  it('copies files and folders into the hovered directory and deduplicates paths', () => {
    const handlers = fixture({ location, busy: false, entry: folder });
    handleNativeDrop({ type: 'drop', position: { x: 10, y: 20 }, paths: ['/tmp/file', '/tmp/folder', '/tmp/file'] }, 1, handlers);
    expect(handlers.transfer).toHaveBeenCalledExactlyOnceWith([{ connection: null, path: '/tmp/file' }, { connection: null, path: '/tmp/folder' }], { connection: 'nas', path: '/共享资料/子目录' });
  });
  it('highlights enter and over, clears leave, and never queues hover events', () => {
    const handlers = fixture();
    handleNativeDrop({ type: 'enter', position: { x: 10, y: 20 }, paths: ['/tmp/file'] }, 1, handlers);
    handleNativeDrop({ type: 'over', position: { x: 30, y: 40 } }, 1, handlers);
    handleNativeDrop({ type: 'leave' }, 1, handlers);
    expect(handlers.highlight).toHaveBeenCalledTimes(2);
    expect(handlers.clear).toHaveBeenCalledTimes(3);
    expect(handlers.target).toHaveBeenCalledTimes(2);
    expect(handlers.transfer).not.toHaveBeenCalled();
  });
  it.each([null, { location, busy: true }, { location, busy: false, entry: { ...folder, isLink: true } }])('rejects drops outside a ready, supported target (%j)', target => {
    const handlers = fixture(target);
    handleNativeDrop({ type: 'drop', position: { x: 10, y: 20 }, paths: ['/tmp/file'] }, 1, handlers);
    expect(handlers.clear).toHaveBeenCalledOnce();
    expect(handlers.transfer).not.toHaveBeenCalled();
  });
  it('ignores empty drops and uses the current directory when hovering a file', () => {
    const handlers = fixture();
    handleNativeDrop({ type: 'drop', position: { x: 10, y: 20 }, paths: [] }, 1, handlers);
    expect(handlers.transfer).not.toHaveBeenCalled();
    expect(dropDestination({ location, busy: false, entry: { ...folder, isDir: false } })).toEqual(location);
  });
});

describe('transfer interactions', () => {
  const task: Task = { id: '1', name: 'folder', source: { connection: 'nas', path: '/docs/folder' },
    destination: { connection: null, path: 'C:\\Users\\Demo' }, moving: false, status: 'success',
    total: 1, done: 1, speed: 0, error: null, conflict: null, canReplace: false, skipped: 0 };
  it('only refreshes the destination, its copied subtree, and moved sources', () => {
    const matches = (path: string) => affectedBy({ connection: null, path }, task, true);
    expect(matches('c:/users/demo/')).toBe(true);
    expect(matches('C:/Users/Demo/folder/a')).toBe(true);
    expect(matches('C:/Users/Demo/folder2')).toBe(false);
    expect(matches('C:/Users/Demo2')).toBe(false);
    expect(affectedBy({connection:'nas', path:'/docs'},task,true)).toBe(false);
    expect(affectedBy({connection:'nas', path:'/docs'},{...task,moving:true},true)).toBe(true);
    expect(affectedBy({connection:'other', path:'/docs'},{...task,moving:true},true)).toBe(false);
    expect(affectedBy({connection:null, path:'C:/Users/Demo/folder (1)'},{...task,targetName:'folder (1)'},true)).toBe(true);
  });
  it('only highlights replace and hides it on type mismatches', () => {
    expect(conflictActions(false).map(a=>a.value)).toEqual(['skip','rename']);
    expect(conflictActions(true).map(a=>a.value)).toEqual(['skip','rename','replace']);
    expect(conflictActions(true).filter(a=>!a.secondary).map(a=>a.value)).toEqual(['replace']);
  });
  it('applies the checkbox to each decision except cancellation', () => {
    for (const action of ['skip','rename','replace']) {
      expect(conflictDecision(action, false)).toBe(action);
      expect(conflictDecision(action, true)).toBe(action + '_all');
    }
    expect(conflictDecision('cancel', true)).toBe('cancel');
  });
  it('scrolls only near the edges, accelerating towards the boundary', () => {
    expect(edgeScroll(9,10,210)).toBe(0);
    expect(edgeScroll(10,10,210)).toBeLessThan(edgeScroll(25,10,210));
    expect(edgeScroll(110,10,210)).toBe(0);
    expect(edgeScroll(205,10,210)).toBeGreaterThan(0);
    expect(edgeScroll(211,10,210)).toBe(0);
  });
});

describe('navigation during a drag', () => {
  it('waits 700 ms per target and requires leaving the return control to go up again', () => {
    const hover = new DragHover();
    expect(hover.ready('folder', 0)).toBe(false);
    expect(hover.ready('return', 600)).toBe(false);
    expect(hover.ready('return', 1299)).toBe(false);
    expect(hover.ready('return', 1300)).toBe(true);
    expect(hover.ready('return', 4000)).toBe(false);
    expect(hover.ready('', 4001)).toBe(false);
    expect(hover.ready('return', 4050)).toBe(false);
    expect(hover.ready('return', 4750)).toBe(true);
  });

  it('stops at the drive, filesystem, and share roots', () => {
    for (const path of ['C:\\', 'C:/', '/']) expect(dragParent({ connection: null, path })).toBeNull();
    expect(dragParent({connection:'nas', path:'/'})).toBeNull();
    expect(dragParent({connection:'nas', path:'/文件/照片'})).toEqual({connection:'nas', path:'/文件'});
    expect(dragParent({connection:null, path:'C:\\Users'})).toEqual({connection:null, path:'C:\\'});
  });

  it('retains only the destination that accepted a native drop', () => {
    const handlers = fixture();
    const position = {x:12,y:30};
    expect(handleNativeDrop({type:'leave'},1,handlers)).toBeUndefined();
    expect(handleNativeDrop({type:'drop',position,paths:[]},1,handlers)).toBeUndefined();
    expect(handleNativeDrop({type:'drop',position,paths:['/tmp/a']},1,handlers)?.location).toEqual(location);
  });
});
