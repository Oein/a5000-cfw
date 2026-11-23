import Ionicons from '@expo/vector-icons/Ionicons';
import { router, useNavigation } from 'expo-router';
import { Image } from 'expo-image';
import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import {
  ActivityIndicator,
  Alert,
  Animated,
  FlatList,
  PanResponder,
  Pressable,
  RefreshControl,
  StyleSheet,
  Text,
  useWindowDimensions,
  View,
  type GestureResponderEvent,
} from 'react-native';
import { useSafeAreaInsets } from 'react-native-safe-area-context';

import type { PhotoItem } from '@/lib/camera';
import { MovieGrid } from '@/components/MovieGrid';
import { ThumbImage } from '@/components/ThumbImage';
import { useCamera } from '@/lib/CameraProvider';
import { DELETE_DETAIL, deletePhotos, deleteQuestion, usePhotosDeleted } from '@/lib/deletions';
import { canSaveToPhotos, megabytes, saveOriginal, type DownloadProgress } from '@/lib/save';
import { useHideTabBar } from '@/lib/tabBar';
import { colors } from '@/lib/theme';
import { toast } from '@/lib/toast';
import { mergeLibrary, type LibraryEntry } from '@/features/library/merge';
import { syncOnce, useSyncState, type SyncedItem } from '@/features/sync/syncEngine';
import { usePrefs } from '@/lib/prefs';

type Entry = LibraryEntry<PhotoItem, SyncedItem>;

const WHERE_ICON = { camera: 'camera', phone: 'phone-portrait', both: 'phone-portrait' } as const;
const WHERE_LABEL = { camera: '카메라에만 있음', phone: '폰에만 있음', both: '폰에 받음' } as const;

function ago(t: number | null) {
  if (!t) return '아직 안 함';
  const s = Math.round((Date.now() - t) / 1000);
  return s < 60 ? '방금' : s < 3600 ? `${Math.round(s / 60)}분 전` : `${Math.round(s / 3600)}시간 전`;
}

const PAGE = 60;
const GAP = 2;
/** Target thumbnail size for the default column count: 3 across an upright phone, more sideways. */
const THUMB_TARGET = 125;
const MIN_COLUMNS = 1;
const MAX_COLUMNS = 12;
/** How far two fingers must spread or pinch before the grid changes by one step. */
const PINCH_STEP = 1.3;
/** Dragging a selection this close to the top or bottom scrolls the grid. */
const AUTO_SCROLL_EDGE = 70;
const AUTO_SCROLL_STEP = 14;
const TOOLBAR_H = 52;

type Touches = { nativeEvent: { touches: readonly { pageX: number; pageY: number }[] } };

/** Distance between the first two fingers, or null with fewer than two down. */
function touchDistance(e: Touches) {
  const t = e.nativeEvent.touches;
  return t.length < 2 ? null : Math.hypot(t[0].pageX - t[1].pageX, t[0].pageY - t[1].pageY);
}

type Saving = { done: number; count: number; file: DownloadProgress | null };

/**
 * 보관함: the camera's photos and the phone's synced copies in one grid, like the Photos app. A
 * badge in the corner says where each one is (camera / phone); with the camera off the phone's
 * copies are still there. Pinch to change the grid size, "선택" to pick camera photos by tapping or
 * by sliding a finger across them, then save them to Photos or delete them.
 */
export default function GalleryScreen() {
  const { client, connected } = useCamera();
  const navigation = useNavigation();
  const { width } = useWindowDimensions();
  const insets = useSafeAreaInsets();
  const [items, setItems] = useState<PhotoItem[]>([]);
  const prefs = usePrefs();
  const { status: syncStatus, items: copies } = useSyncState();
  const [total, setTotal] = useState<number | null>(null);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const loadingRef = useRef(false);

  const [columnStep, setColumnStep] = useState(0);
  const pinchStart = useRef<number | null>(null);
  const pinchRatio = useRef(1);
  const pinchFocus = useRef({ pageX: 0, pageY: 0 });
  // Live pinch like Photos: the grid scales under the fingers, then settles on a column count
  const [pinchScale] = useState(() => new Animated.Value(1));
  const [pinchOrigin, setPinchOrigin] = useState({ x: 0, y: 0 });
  const [pinching, setPinching] = useState(false);
  /** Where a re-laid-out grid opens, so the photo under the fingers stays put. */
  const [startOffset, setStartOffset] = useState(0);

  const [selecting, setSelecting] = useState(false);
  const [selected, setSelected] = useState<ReadonlySet<number>>(new Set());
  const [saving, setSaving] = useState<Saving | null>(null);
  const [saveMessage, setSaveMessage] = useState<string | null>(null);
  /** 사진 or 동영상, switched in the title bar. */
  const [kind, setKind] = useState<'photos' | 'movies'>('photos');

  // Camera listing (only while connected) merged with the phone's copies
  const entries = useMemo(() => {
    const camera = connected ? items : [];
    return mergeLibrary(camera, total !== null && camera.length >= total, copies);
  }, [connected, items, total, copies]);

  // First page whenever the camera (re)appears; state is only set from the async callbacks
  useEffect(() => {
    if (!connected) return;
    let cancelled = false;
    client.photos(0, PAGE).then(
      (page) => {
        if (cancelled) return;
        setTotal(page.total);
        setItems(page.items);
        setError(null);
      },
      (e) => !cancelled && setError(String(e)),
    );
    return () => {
      cancelled = true;
    };
  }, [connected, client]);

  /** Pull-to-refresh (reset) and infinite scroll (append). */
  const load = useCallback(
    async (reset: boolean) => {
      if (loadingRef.current) return;
      loadingRef.current = true;
      setLoading(true);
      try {
        const page = await client.photos(reset ? 0 : items.length, PAGE);
        setTotal(page.total);
        setItems((prev) => (reset ? page.items : [...prev, ...page.items]));
        setError(null);
      } catch (e) {
        setError(String(e));
      } finally {
        loadingRef.current = false;
        setLoading(false);
      }
    },
    [client, items.length],
  );

  const stopSelecting = useCallback(() => {
    setSelecting(false);
    setSelected(new Set());
  }, []);

  useHideTabBar('gallery', selecting);

  // 사진 | 동영상 and "선택" / "취소" in the title bar, and the selection toolbar in place of the tab bar
  useLayoutEffect(() => {
    navigation.setOptions({
      headerTitle: () => (
        <View style={styles.segmented}>
          {(['photos', 'movies'] as const).map((k) => (
            <Pressable
              key={k}
              onPress={() => {
                if (k === kind) return;
                stopSelecting();
                setKind(k);
              }}
              style={[styles.segment, k === kind && styles.segmentActive]}
              accessibilityRole="tab"
              accessibilityState={{ selected: k === kind }}>
              <Text style={[styles.segmentText, k === kind && styles.segmentTextActive]}>{k === 'photos' ? '사진' : '동영상'}</Text>
            </Pressable>
          ))}
        </View>
      ),
      unstable_headerRightItems: () =>
        kind === 'movies'
          ? []
          : [
              {
                type: 'button',
                label: selecting ? '취소' : '선택',
                tintColor: colors.accent,
                disabled: !!saving || !connected || items.length === 0,
                onPress: selecting ? stopSelecting : () => setSelecting(true),
              },
            ],
    });
  }, [navigation, selecting, saving, items.length, stopSelecting, kind, connected]);

  const toggle = (id: number) =>
    setSelected((prev) => {
      const next = new Set(prev);
      if (!next.delete(id)) next.add(id);
      return next;
    });

  const allSelected = items.length > 0 && selected.size === items.length;
  const toggleAll = () => setSelected(allSelected ? new Set() : new Set(items.map((item) => item.id)));

  const saveSelected = async () => {
    if (selected.size === 0 || saving) return;
    setSaveMessage(null);
    if (!(await canSaveToPhotos())) {
      setSaveMessage('사진 보관함 접근 권한이 필요해요');
      return;
    }
    // In grid order (newest first), whatever order they were picked in
    const picked = items.filter((item) => selected.has(item.id));
    const ids = picked.map((item) => item.id);
    let failed = 0;
    for (let i = 0; i < ids.length; i++) {
      setSaving({ done: i, count: ids.length, file: null });
      try {
        await saveOriginal(client, picked[i], (file) => setSaving({ done: i, count: ids.length, file }));
      } catch {
        failed++;
      }
    }
    setSaving(null);
    setSaveMessage(failed === 0 ? `${ids.length}장을 사진 앱에 저장했어요` : `${ids.length - failed}장 저장, ${failed}장 실패`);
    if (failed === 0) stopSelecting();
  };

  // Gone from the camera, here or in the viewer
  usePhotosDeleted((ids) => {
    const gone = new Set(ids);
    setItems((prev) => prev.filter((item) => !gone.has(item.id)));
    setTotal((prev) => (prev === null ? prev : Math.max(0, prev - ids.length)));
    setSelected((prev) => new Set([...prev].filter((id) => !gone.has(id))));
  });

  const deleteSelected = () => {
    if (selected.size === 0 || saving) return;
    const ids = items.filter((item) => selected.has(item.id)).map((item) => item.id);
    Alert.alert(deleteQuestion(ids.length), DELETE_DETAIL, [
      { text: '취소', style: 'cancel' },
      {
        text: '삭제',
        style: 'destructive',
        onPress: async () => {
          setSaveMessage(null);
          try {
            const r = await deletePhotos(client, ids);
            setSaveMessage(r.failed.length ? `${r.deleted.length}장 삭제, ${r.failed.length}장 실패` : `${r.deleted.length}장을 삭제했어요`);
            if (!r.failed.length) stopSelecting();
          } catch (e) {
            setSaveMessage(`삭제 실패: ${String(e)}`);
          }
        },
      },
    ]);
  };

  const baseColumns = Math.max(3, Math.round(width / THUMB_TARGET));
  const columns = Math.max(MIN_COLUMNS, Math.min(MAX_COLUMNS, baseColumns + columnStep));
  const size = (width - GAP * (columns - 1)) / columns;

  // --- drag to select ----------------------------------------------------------------------
  // Like Photos: while selecting, a sideways slide from a photo selects (or, starting on a
  // selected one, deselects) everything between it and the finger, then may go up and down.
  const list = useRef<FlatList<Entry>>(null);
  const grid = useRef<View>(null);
  const gridOrigin = useRef({ x: 0, y: 0, height: 0 });
  const scrollY = useRef(0);
  /** The status line above the grid: cells start below it. */
  const headerH = useRef(0);
  const drag = useRef<{ start: number; add: boolean; base: ReadonlySet<number>; x: number; y: number } | null>(null);
  const autoScroll = useRef<ReturnType<typeof setInterval> | null>(null);
  const live = useRef({ selecting, items: entries, columns, size, selected });
  useLayoutEffect(() => {
    live.current = { selecting, items: entries, columns, size, selected };
  });

  const cellAt = (pageX: number, pageY: number) => {
    const { items: list, columns: cols, size: cell } = live.current;
    const x = pageX - gridOrigin.current.x;
    const y = pageY - gridOrigin.current.y + scrollY.current - headerH.current;
    const col = Math.max(0, Math.min(cols - 1, Math.floor(x / (cell + GAP))));
    const row = Math.max(0, Math.floor(y / (cell + GAP)));
    return Math.min(list.length - 1, row * cols + col);
  };

  const applyDrag = () => {
    const d = drag.current;
    if (!d) return;
    const { items: list } = live.current;
    const end = cellAt(d.x, d.y);
    const next = new Set(d.base);
    for (let i = Math.min(d.start, end); i <= Math.max(d.start, end); i++) {
      const photo = list[i].photo; // phone-only copies can't be picked (nothing to save or delete on the camera)
      if (!photo) continue;
      if (d.add) next.add(photo.id);
      else next.delete(photo.id);
    }
    setSelected(next);
  };

  const stopAutoScroll = () => {
    if (autoScroll.current) clearInterval(autoScroll.current);
    autoScroll.current = null;
  };

  const updateAutoScroll = () => {
    const d = drag.current;
    const { y, height } = gridOrigin.current;
    const direction = !d ? 0 : d.y < y + AUTO_SCROLL_EDGE ? -1 : d.y > y + height - AUTO_SCROLL_EDGE ? 1 : 0;
    if (direction === 0) return stopAutoScroll();
    if (autoScroll.current) return;
    autoScroll.current = setInterval(() => {
      const dragging = drag.current;
      const edge = gridOrigin.current;
      const dir = !dragging ? 0 : dragging.y < edge.y + AUTO_SCROLL_EDGE ? -1 : dragging.y > edge.y + edge.height - AUTO_SCROLL_EDGE ? 1 : 0;
      if (dir === 0) return stopAutoScroll();
      const offset = Math.max(0, scrollY.current + dir * AUTO_SCROLL_STEP);
      list.current?.scrollToOffset({ offset, animated: false });
      scrollY.current = offset;
      applyDrag();
    }, 16);
  };

  // The handlers only read refs, and only while a gesture runs (as in Controls' ScrubChip)
  // eslint-disable-next-line react-hooks/refs
  const [dragResponder] = useState(() =>
    PanResponder.create({
      onMoveShouldSetPanResponderCapture: (e, g) =>
        live.current.selecting && e.nativeEvent.touches.length === 1 && Math.abs(g.dx) > 10 && Math.abs(g.dx) > Math.abs(g.dy) * 1.5,
      onPanResponderTerminationRequest: () => false,
      onPanResponderGrant: (_, g) => {
        const start = cellAt(g.x0, g.y0);
        const { items: list, selected: current } = live.current;
        if (start < 0 || !list[start]) return;
        const first = list[start].photo;
        drag.current = { start, add: !first || !current.has(first.id), base: current, x: g.moveX, y: g.moveY };
        applyDrag();
      },
      onPanResponderMove: (_, g) => {
        if (!drag.current) return;
        drag.current.x = g.moveX;
        drag.current.y = g.moveY;
        applyDrag();
        updateAutoScroll();
      },
      onPanResponderRelease: () => {
        drag.current = null;
        stopAutoScroll();
      },
      onPanResponderTerminate: () => {
        drag.current = null;
        stopAutoScroll();
      },
    }),
  );
  useEffect(() => stopAutoScroll, []);

  // Pinch: raw touches (the list keeps its own gestures). While two fingers are down the grid scales
  // live around their midpoint; on release it snaps to the nearest column count, keeping the photo
  // that was under the fingers in place, and the scale eases from where the fingers left it.
  const pinchHandlers = {
    onTouchStart: (e: GestureResponderEvent) => {
      const d = touchDistance(e);
      if (!d) return;
      const [a, b] = e.nativeEvent.touches;
      pinchStart.current = d;
      pinchRatio.current = 1;
      pinchFocus.current = { pageX: (a.pageX + b.pageX) / 2, pageY: (a.pageY + b.pageY) / 2 };
      setPinchOrigin({ x: pinchFocus.current.pageX - gridOrigin.current.x, y: pinchFocus.current.pageY - gridOrigin.current.y });
      setPinching(true);
      pinchScale.setValue(1);
    },
    onTouchMove: (e: GestureResponderEvent) => {
      const d = touchDistance(e);
      if (!d || !pinchStart.current) return;
      pinchRatio.current = Math.max(0.35, Math.min(3, d / pinchStart.current));
      pinchScale.setValue(pinchRatio.current);
    },
    onTouchEnd: () => {
      if (pinchStart.current === null) return;
      const ratio = pinchRatio.current;
      pinchStart.current = null;
      setPinching(false);
      // One step per PINCH_STEP of spread; spreading means fewer, bigger thumbnails
      const steps = Math.round(Math.log(ratio) / Math.log(PINCH_STEP));
      const next = Math.max(MIN_COLUMNS, Math.min(MAX_COLUMNS, columns - steps));
      if (next !== columns && entries.length) {
        const anchor = cellAt(pinchFocus.current.pageX, pinchFocus.current.pageY);
        const nextSize = (width - GAP * (next - 1)) / next;
        const focusY = pinchFocus.current.pageY - gridOrigin.current.y;
        const offset = Math.max(0, headerH.current + Math.floor(anchor / next) * (nextSize + GAP) + nextSize / 2 - focusY);
        scrollY.current = offset;
        setStartOffset(offset);
        setColumnStep(next - baseColumns);
        // Thumbnails were size × ratio on screen; start the new grid at that size and ease to 1
        pinchScale.setValue((size * ratio) / nextSize);
      }
      Animated.spring(pinchScale, { toValue: 1, useNativeDriver: true, speed: 18, bounciness: 4 }).start();
    },
  };

  if (kind === 'movies') {
    return <MovieGrid client={client} connected={connected} width={width} />;
  }

  const refresh = async () => {
    if (!connected) {
      toast('카메라에 연결되면 새로 받아와요', 'info');
      return;
    }
    load(true);
    if (prefs.syncLevel !== 'off') syncOnce(client).catch(() => {});
  };
  const statusLine = !connected
    ? `카메라 연결 안 됨 · 폰에 받은 ${copies.length}장`
    : prefs.syncLevel === 'off'
      ? '자동으로 받기 꺼짐 — 설정에서 켤 수 있어요'
      : syncStatus.running
        ? '폰으로 받는 중…'
        : `폰에 ${copies.length}장 · 마지막으로 받음 ${ago(syncStatus.lastRun)}${syncStatus.pending > 0 ? ` · ${syncStatus.pending}장 남음` : ''}`;

  const progressFraction = saving ? (saving.done + (saving.file && saving.file.total > 0 ? saving.file.written / saving.file.total : 0)) / saving.count : 0;

  return (
    <View style={styles.screen}>
      <View
        ref={grid}
        style={styles.screen}
        onLayout={() =>
          grid.current?.measureInWindow((x, y, _w, height) => {
            gridOrigin.current = { x, y, height };
          })
        }
        {...pinchHandlers}
        {...dragResponder.panHandlers}>
        <Animated.View style={[styles.screen, { transform: [{ scale: pinchScale }], transformOrigin: [pinchOrigin.x, pinchOrigin.y, 0] }]}>
          <FlatList
            ref={list}
            // numColumns can't change on a mounted list; the new one opens where the pinch was
            key={columns}
            contentOffset={{ x: 0, y: startOffset }}
            scrollEnabled={!pinching}
            style={styles.screen}
            data={entries}
            numColumns={columns}
            keyExtractor={(entry) => entry.key}
            columnWrapperStyle={columns > 1 ? { gap: GAP } : undefined}
            contentContainerStyle={{ gap: GAP, paddingBottom: selecting ? TOOLBAR_H + insets.bottom : 0 }}
            onScroll={(e) => {
              scrollY.current = e.nativeEvent.contentOffset.y;
            }}
            scrollEventThrottle={16}
            refreshControl={<RefreshControl refreshing={loading && items.length === 0} onRefresh={refresh} tintColor={colors.textDim} />}
            ListHeaderComponent={
              <View style={styles.status} onLayout={(e) => (headerH.current = e.nativeEvent.layout.height + GAP)}>
                <Ionicons name={connected ? 'phone-portrait-outline' : 'cloud-offline-outline'} size={14} color={connected ? colors.ok : colors.textDim} />
                <Text style={styles.statusText}>{statusLine}</Text>
                {syncStatus.lastError ? <Text style={styles.statusError}>{syncStatus.lastError}</Text> : null}
              </View>
            }
            ListEmptyComponent={
              loading ? null : (
                <View style={styles.empty}>
                  <Ionicons name="images-outline" size={42} color={colors.textDim} />
                  <Text style={styles.emptyTitle}>{connected ? '사진이 없어요' : '아직 폰에 받은 사진이 없어요'}</Text>
                  <Text style={styles.emptyText}>
                    {connected
                      ? '카메라로 찍으면 여기에 나오고, 자동으로 폰에도 받아 둬요.'
                      : '카메라에 연결되면 사진이 나오고, 폰으로 받은 사진은 카메라가 꺼져 있어도 여기서 볼 수 있어요.'}
                  </Text>
                </View>
              )
            }
            onEndReachedThreshold={1.5}
            onEndReached={() => {
              if (connected && total !== null && items.length < total) load(false);
            }}
            ListFooterComponent={
              loading && items.length > 0 ? (
                <ActivityIndicator style={styles.footer} color={colors.textDim} />
              ) : error ? (
                <Text style={styles.error}>{error}</Text>
              ) : entries.length ? (
                <Text style={styles.count}>
                  {connected && total !== null ? `카메라 ${total}장 · ` : ''}
                  {`폰 ${copies.length}장`}
                </Text>
              ) : null
            }
            extraData={selected}
            renderItem={({ item: entry }) => {
              const photo = entry.photo;
              const isSelected = selecting && !!photo && selected.has(photo.id);
              const cell = { width: size, height: size, backgroundColor: colors.panel };
              return (
                <Pressable
                  onPress={() => {
                    if (selecting) return photo ? toggle(photo.id) : toast('폰에만 있는 사진은 고를 수 없어요', 'info');
                    if (photo && connected) router.push(`/photo/${photo.id}`);
                    else router.push({ pathname: '/library/[key]', params: { key: entry.key } });
                  }}
                  onLongPress={() => {
                    // Long press starts selecting with this photo
                    if (!selecting && photo && connected) {
                      setSelecting(true);
                      setSelected(new Set([photo.id]));
                    }
                  }}
                  accessibilityLabel={`사진, ${WHERE_LABEL[entry.where]}`}
                  style={selecting && !photo ? { opacity: 0.35 } : undefined}>
                  {/* The phone's copy when there is one (works offline, no download); "small" is already upright */}
                  {entry.copy?.thumb ? (
                    <Image source={{ uri: entry.copy.thumb }} style={cell} contentFit="cover" recyclingKey={entry.key} />
                  ) : photo ? (
                    <ThumbImage client={client} item={photo} style={cell} />
                  ) : (
                    <View style={cell} />
                  )}
                  <View style={[styles.where, entry.where === 'camera' && styles.whereCamera]} pointerEvents="none">
                    <Ionicons name={WHERE_ICON[entry.where]} size={10} color="#fff" />
                  </View>
                  {photo?.raw && (
                    <View style={styles.badge}>
                      <Text style={styles.badgeText}>RAW</Text>
                    </View>
                  )}
                  {isSelected && (
                    <>
                      <View style={styles.selectedTint} pointerEvents="none" />
                      <View style={styles.check} pointerEvents="none">
                        <Ionicons name="checkmark" size={14} color="#fff" />
                      </View>
                    </>
                  )}
                </Pressable>
              );
            }}
          />
        </Animated.View>
      </View>

      {selecting && (
        <View style={[styles.toolbar, { paddingBottom: insets.bottom, height: TOOLBAR_H + insets.bottom }]}>
          {saving ? (
            <View style={styles.saveProgress}>
              <View style={styles.progressTrack}>
                <View style={[styles.progressFill, { width: `${Math.round(progressFraction * 100)}%` }]} />
              </View>
              <Text style={styles.toolbarText}>
                {saving.done + 1} / {saving.count}장 받는 중
                {saving.file && saving.file.total > 0 ? ` · ${megabytes(saving.file.written)} / ${megabytes(saving.file.total)} MB` : ''}
              </Text>
            </View>
          ) : (
            <>
              <View style={styles.toolGroup}>
                <Pressable
                  onPress={saveSelected}
                  disabled={selected.size === 0}
                  style={({ pressed }) => [styles.toolButton, pressed && { opacity: 0.6 }]}
                  accessibilityRole="button"
                  accessibilityLabel="선택한 사진을 사진 앱에 저장">
                  <Ionicons name="download-outline" size={24} color={selected.size === 0 ? colors.textDim : colors.accent} />
                </Pressable>
                <Pressable
                  onPress={deleteSelected}
                  disabled={selected.size === 0}
                  style={({ pressed }) => [styles.toolButton, pressed && { opacity: 0.6 }]}
                  accessibilityRole="button"
                  accessibilityLabel="선택한 사진 삭제">
                  <Ionicons name="trash-outline" size={22} color={selected.size === 0 ? colors.textDim : colors.danger} />
                </Pressable>
              </View>
              <Text style={styles.toolbarTitle}>{selected.size > 0 ? `${selected.size}장의 사진이 선택됨` : '항목 선택'}</Text>
              <Pressable onPress={toggleAll} style={styles.toolButton} accessibilityRole="button">
                <Text style={styles.toolLink}>{allSelected ? '선택 해제' : '모두 선택'}</Text>
              </Pressable>
            </>
          )}
        </View>
      )}

      {saveMessage && !saving && (
        <Pressable style={[styles.toast, { bottom: (selecting ? TOOLBAR_H + insets.bottom : 0) + 12 }]} onPress={() => setSaveMessage(null)}>
          <Text style={styles.toastText}>{saveMessage}</Text>
        </Pressable>
      )}
    </View>
  );
}

const styles = StyleSheet.create({
  screen: { flex: 1, backgroundColor: colors.background },
  status: { flexDirection: 'row', alignItems: 'center', flexWrap: 'wrap', gap: 6, paddingHorizontal: 14, paddingVertical: 8 },
  statusText: { color: colors.textDim, fontSize: 13 },
  statusError: { color: colors.danger, fontSize: 12, width: '100%' },
  empty: { alignItems: 'center', padding: 40, gap: 10 },
  emptyTitle: { color: colors.text, fontSize: 17, fontWeight: '600' },
  emptyText: { color: colors.textDim, textAlign: 'center', lineHeight: 20 },
  count: { color: colors.textDim, fontSize: 13, padding: 20, textAlign: 'center' },
  footer: { padding: 20 },
  error: { color: colors.danger, padding: 16, textAlign: 'center' },
  segmented: { flexDirection: 'row', padding: 2, borderRadius: 9, backgroundColor: 'rgba(255,255,255,0.1)' },
  segment: { paddingHorizontal: 16, paddingVertical: 4, borderRadius: 7 },
  segmentActive: { backgroundColor: 'rgba(255,255,255,0.22)' },
  segmentText: { color: colors.textDim, fontSize: 14, fontWeight: '600' },
  segmentTextActive: { color: colors.text },
  // Where the photo is, top-left: phone (on the phone, maybe also on the camera) or camera (not yet on the phone)
  where: {
    position: 'absolute',
    left: 4,
    top: 4,
    width: 18,
    height: 18,
    borderRadius: 9,
    alignItems: 'center',
    justifyContent: 'center',
    backgroundColor: 'rgba(48,209,88,0.85)',
  },
  whereCamera: { backgroundColor: 'rgba(0,0,0,0.55)' },
  badge: {
    position: 'absolute',
    left: 4,
    bottom: 4,
    backgroundColor: 'rgba(0,0,0,0.6)',
    borderRadius: 4,
    paddingHorizontal: 4,
  },
  badgeText: { color: colors.text, fontSize: 10, fontWeight: '700' },
  selectedTint: { position: 'absolute', top: 0, left: 0, right: 0, bottom: 0, backgroundColor: 'rgba(255,255,255,0.18)' },
  check: {
    position: 'absolute',
    right: 5,
    bottom: 5,
    width: 22,
    height: 22,
    borderRadius: 11,
    borderCurve: 'continuous',
    backgroundColor: colors.accent,
    borderWidth: 1.5,
    borderColor: '#fff',
    alignItems: 'center',
    justifyContent: 'center',
  },
  toolbar: {
    position: 'absolute',
    left: 0,
    right: 0,
    bottom: 0,
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
    paddingHorizontal: 8,
    backgroundColor: colors.panel,
    borderTopWidth: StyleSheet.hairlineWidth,
    borderTopColor: colors.panelBorder,
  },
  toolButton: { minWidth: 44, height: 44, paddingHorizontal: 8, alignItems: 'center', justifyContent: 'center' },
  toolGroup: { flexDirection: 'row', alignItems: 'center' },
  toolbarTitle: { color: colors.text, fontSize: 15, fontWeight: '600' },
  toolLink: { color: colors.accent, fontSize: 15 },
  toolbarText: { color: colors.textDim, fontSize: 13, textAlign: 'center', fontVariant: ['tabular-nums'] },
  saveProgress: { flex: 1, gap: 6, paddingHorizontal: 12 },
  progressTrack: { height: 4, borderRadius: 2, backgroundColor: 'rgba(255,255,255,0.15)', overflow: 'hidden' },
  progressFill: { height: '100%', backgroundColor: colors.accent },
  toast: {
    position: 'absolute',
    alignSelf: 'center',
    paddingHorizontal: 16,
    paddingVertical: 10,
    borderRadius: 20,
    borderCurve: 'continuous',
    backgroundColor: 'rgba(40,40,42,0.95)',
  },
  toastText: { color: colors.text, fontSize: 14 },
});
