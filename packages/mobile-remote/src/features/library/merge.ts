/**
 * One library for the camera's photos and the phone's synced copies (pure, runs under node --test).
 *
 * Each entry says where the photo is: on the camera only, on the phone only (the camera is off or
 * the photo is gone from its card), or both. While the camera's listing is still paging in, phone
 * copies older than the oldest listed photo wait, so they don't jump ahead of camera photos that
 * haven't loaded yet.
 */

export type CameraPhoto = { id: number; date: number };
export type PhoneCopy = { key: string; id: number; date: number };

export type Where = 'camera' | 'phone' | 'both';

export type LibraryEntry<P extends CameraPhoto, S extends PhoneCopy> = {
  key: string;
  date: number;
  where: Where;
  photo: P | null;
  copy: S | null;
};

/** Same key the sync engine uses: ids repeat after a card format, the capture time tells them apart. */
export const photoKey = (p: CameraPhoto) => `${p.id}-${p.date}`;

export function mergeLibrary<P extends CameraPhoto, S extends PhoneCopy>(
  camera: readonly P[],
  /** the camera's listing has every photo (no more pages) */
  cameraComplete: boolean,
  copies: readonly S[],
): LibraryEntry<P, S>[] {
  const byKey = new Map(copies.map((c) => [c.key, c]));
  const out: LibraryEntry<P, S>[] = [];
  const onCamera = new Set<string>();
  for (const p of camera) {
    const key = photoKey(p);
    onCamera.add(key);
    const copy = byKey.get(key) ?? null;
    out.push({ key, date: p.date, where: copy ? 'both' : 'camera', photo: p, copy });
  }
  const oldest = camera.length ? Math.min(...camera.map((p) => p.date)) : Infinity;
  const cutoff = cameraComplete || camera.length === 0 ? -Infinity : oldest;
  for (const c of copies) {
    if (onCamera.has(c.key) || c.date < cutoff) continue;
    out.push({ key: c.key, date: c.date, where: 'phone', photo: null, copy: c });
  }
  return out.sort((a, b) => b.date - a.date);
}
