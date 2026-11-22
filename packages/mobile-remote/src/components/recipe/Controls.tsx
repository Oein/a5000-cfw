import Ionicons from '@expo/vector-icons/Ionicons';
import * as Haptics from 'expo-haptics';
import { useState } from 'react';
import { Pressable, StyleSheet, Text, View, type LayoutChangeEvent, type GestureResponderEvent, type ViewStyle } from 'react-native';

import { colors } from '@/lib/theme';
import { wbCastColor } from '@/features/recipes/swatch';
import type { Recipe } from '@/features/recipes/model';

const tick = () => Haptics.selectionAsync().catch(() => {});

/** Three-band colour chip showing a recipe's look. */
export function Swatch({ stops, size = 40, radius = 10 }: { stops: [string, string, string]; size?: number; radius?: number }) {
  return (
    <View style={[styles.swatch, { width: size, height: size, borderRadius: radius }]}>
      {stops.map((c, i) => (
        <View key={i} style={{ flex: 1, backgroundColor: c }} />
      ))}
    </View>
  );
}

const THUMB = 28;

/**
 * A stepped slider for min..max (−3…+3): drag or tap anywhere on the track, it snaps to each step
 * with a haptic tick. The fill grows from 0 so the sign reads at a glance; tapping the value resets
 * to 0. While a finger is on it the screen should hold still ({@code onActiveChange}).
 */
export function ValueStrip({
  label,
  value,
  min,
  max,
  onChange,
  format = (v) => (v > 0 ? `+${v}` : String(v)),
  disabled,
  onActiveChange,
  home = 0,
  tickEvery = 1,
  trackStyle,
  thumbColor,
}: {
  label: string;
  value: number;
  min: number;
  max: number;
  onChange: (v: number) => void;
  format?: (v: number) => string;
  disabled?: boolean;
  onActiveChange?: (active: boolean) => void;
  /** where the fill starts and where tapping the value returns to */
  home?: number;
  /** draw a tick every N steps (the home tick is always drawn); 0 = none */
  tickEvery?: number;
  /** replaces the plain track, e.g. a gradient — then no fill is drawn */
  trackStyle?: ViewStyle;
  thumbColor?: string;
}) {
  const [width, setWidth] = useState(0);
  const [active, setActive] = useState(false);
  const steps = max - min;
  const span = Math.max(1, width - THUMB);
  const xOf = (v: number) => THUMB / 2 + ((v - min) / steps) * span;
  const pick = (e: GestureResponderEvent) => {
    if (!width || disabled) return;
    const v = Math.max(min, Math.min(max, Math.round(((e.nativeEvent.locationX - THUMB / 2) / span) * steps) + min));
    if (v !== value) {
      tick();
      onChange(v);
    }
  };
  const end = () => {
    setActive(false);
    onActiveChange?.(false);
  };
  const zeroX = xOf(Math.max(min, Math.min(max, home)));
  const x = xOf(value);
  const ticks = Array.from({ length: steps + 1 }, (_, i) => min + i).filter((v) => v === home || (tickEvery > 0 && v % tickEvery === 0));
  const off = value !== home;
  return (
    <View
      style={styles.stripRow}
      accessible
      accessibilityRole="adjustable"
      accessibilityLabel={label}
      accessibilityValue={{ text: format(value) }}
      accessibilityActions={[{ name: 'increment' }, { name: 'decrement' }]}
      onAccessibilityAction={(e) => {
        if (e.nativeEvent.actionName === 'increment' && value < max) onChange(value + 1);
        if (e.nativeEvent.actionName === 'decrement' && value > min) onChange(value - 1);
      }}>
      <View style={styles.stripHead}>
        <Text style={styles.stripLabel}>{label}</Text>
        <Pressable
          hitSlop={10}
          disabled={disabled || !off}
          onPress={() => {
            tick();
            onChange(home);
          }}
          accessibilityLabel={`${label} 되돌리기`}
          style={styles.stripValueWrap}>
          {off ? <Ionicons name="arrow-undo" size={12} color={colors.textDim} /> : null}
          <Text style={[styles.stripValue, off && !trackStyle && { color: colors.accent }, trackStyle && { color: colors.text }]}>{format(value)}</Text>
        </Pressable>
      </View>
      <View
        style={[styles.slider, disabled && styles.disabled]}
        onLayout={(e: LayoutChangeEvent) => setWidth(e.nativeEvent.layout.width)}
        onStartShouldSetResponder={() => !disabled}
        onMoveShouldSetResponder={() => !disabled}
        onResponderGrant={(e) => {
          setActive(true);
          onActiveChange?.(true);
          pick(e);
        }}
        onResponderMove={pick}
        onResponderTerminationRequest={() => false}
        onResponderRelease={end}
        onResponderTerminate={end}>
        <View pointerEvents="none" style={[styles.track, { left: THUMB / 2, right: THUMB / 2 }, trackStyle]} />
        {width ? (
          <>
            {trackStyle ? null : <View pointerEvents="none" style={[styles.trackFill, { left: Math.min(x, zeroX), width: Math.abs(x - zeroX) }]} />}
            {trackStyle ? null : ticks.map((v) => (
              <View
                key={v}
                pointerEvents="none"
                style={[v === home ? styles.tickZero : styles.tick, { left: xOf(v) - (v === home ? 1 : 1.5) }, ((v > home && v <= value) || (v < home && v >= value)) && { backgroundColor: 'rgba(0,0,0,0.35)' }]}
              />
            ))}
            <View pointerEvents="none" style={[styles.thumb, active && styles.thumbActive, { left: x - THUMB / 2 }, thumbColor ? { backgroundColor: thumbColor, borderWidth: 3, borderColor: '#fff' } : null]} />
          </>
        ) : null}
      </View>
    </View>
  );
}

/** Segmented control. */
export function Segmented<T extends string | number>({
  values,
  value,
  onChange,
  label,
}: {
  values: readonly T[];
  value: T;
  onChange: (v: T) => void;
  label: (v: T) => string;
}) {
  return (
    <View style={styles.segmented}>
      {values.map((v) => {
        const selected = v === value;
        return (
          <Pressable
            key={String(v)}
            onPress={() => {
              if (!selected) tick();
              onChange(v);
            }}
            style={[styles.segment, selected && styles.segmentSelected]}
            accessibilityRole="button"
            accessibilityState={{ selected }}>
            <Text style={[styles.segmentText, selected && styles.segmentTextSelected]} numberOfLines={1}>
              {label(v)}
            </Text>
          </Pressable>
        );
      })}
    </View>
  );
}

/** Tiles in a grid, each with an optional swatch; for styles and picture effects. */
export function TileGrid<T extends string>({
  values,
  value,
  onChange,
  label,
  swatch,
  columns = 3,
  disabled,
}: {
  values: readonly T[];
  value: T;
  onChange: (v: T) => void;
  label: (v: T) => string;
  swatch?: (v: T) => [string, string, string];
  columns?: number;
  disabled?: boolean;
}) {
  return (
    <View style={[styles.grid, disabled && styles.disabled]}>
      {values.map((v) => {
        const selected = v === value;
        return (
          <Pressable
            key={v}
            disabled={disabled}
            onPress={() => {
              if (!selected) tick();
              onChange(v);
            }}
            style={[styles.tile, { width: `${100 / columns - 2}%` }, selected && styles.tileSelected]}
            accessibilityRole="button"
            accessibilityState={{ selected }}>
            {swatch ? <Swatch stops={swatch(v)} size={22} radius={6} /> : null}
            <Text style={[styles.tileText, selected && { color: colors.accent }]} numberOfLines={1}>
              {label(v)}
            </Text>
          </Pressable>
        );
      })}
    </View>
  );
}

const PAD_STEPS = 15; // -7..+7

/**
 * White balance fine-tune as a 2D pad, like the camera's own: x = blue (−) … amber (+),
 * y = magenta (−) … green (+), recipe-file convention. Tap or drag. The colours are the cast the
 * photo gets, on top of the kelvin setting's own cast.
 */
export function WbPad({
  amberBlue,
  greenMagenta,
  onChange,
  disabled,
  onActiveChange,
  whiteBalance = 'auto',
}: {
  amberBlue: number;
  greenMagenta: number;
  /** the recipe's kelvin (or auto): the pad's centre takes its cast, so both controls agree */
  whiteBalance?: Recipe['whiteBalance'];
  onChange: (ab: number, gm: number) => void;
  disabled?: boolean;
  /** true while a finger is on the pad: the screen should stop scrolling / swipe-back meanwhile. */
  onActiveChange?: (active: boolean) => void;
}) {
  const [size, setSize] = useState(0);
  const cell = size / PAD_STEPS;
  const pick = (e: GestureResponderEvent) => {
    if (!size || disabled) return;
    const { locationX, locationY } = e.nativeEvent;
    const ab = Math.max(-7, Math.min(7, Math.floor(locationX / cell) - 7));
    const gm = Math.max(-7, Math.min(7, 7 - Math.floor(locationY / cell)));
    if (ab !== amberBlue || gm !== greenMagenta) {
      tick();
      onChange(ab, gm);
    }
  };
  return (
    <View style={styles.padWrap}>
      <Text style={styles.padAxis}>G</Text>
      <View style={styles.padRow}>
        <Text style={styles.padAxis}>B</Text>
        <View
          style={[styles.pad, { backgroundColor: wbCastColor({ whiteBalance, amberBlue: 0, greenMagenta: 0 }, 62) }, disabled && styles.disabled]}
          onLayout={(e: LayoutChangeEvent) => setSize(e.nativeEvent.layout.width)}
          onStartShouldSetResponder={() => !disabled}
          onMoveShouldSetResponder={() => !disabled}
          onResponderGrant={(e) => {
            onActiveChange?.(true);
            pick(e);
          }}
          onResponderMove={pick}
          // Keep the drag: the scroll view / back gesture must not take it over mid-adjustment
          onResponderTerminationRequest={() => false}
          onResponderRelease={() => onActiveChange?.(false)}
          onResponderTerminate={() => onActiveChange?.(false)}
          accessibilityLabel="화이트 밸런스 미세조정"
          accessibilityValue={{ text: `A-B ${amberBlue}, G-M ${greenMagenta}` }}
          accessibilityRole="adjustable"
          // Not drag-only: swipe up/down moves A-B, and the actions menu has the G-M axis and reset
          accessibilityActions={[
            { name: 'increment', label: '앰버 쪽으로' },
            { name: 'decrement', label: '블루 쪽으로' },
            { name: 'green', label: '그린 쪽으로' },
            { name: 'magenta', label: '마젠타 쪽으로' },
            { name: 'reset', label: '초기화' },
          ]}
          onAccessibilityAction={(e) => {
            const a = e.nativeEvent.actionName;
            const c = (v: number) => Math.max(-7, Math.min(7, v));
            if (a === 'increment') onChange(c(amberBlue + 1), greenMagenta);
            if (a === 'decrement') onChange(c(amberBlue - 1), greenMagenta);
            if (a === 'green') onChange(amberBlue, c(greenMagenta + 1));
            if (a === 'magenta') onChange(amberBlue, c(greenMagenta - 1));
            if (a === 'reset') onChange(0, 0);
          }}>
          {/* the real shift as colour: blue ↔ amber across, magenta ↔ green up the pad */}
          <View pointerEvents="none" style={[StyleSheet.absoluteFill, styles.padAB]} />
          <View pointerEvents="none" style={[StyleSheet.absoluteFill, styles.padGM]} />
          <View style={[styles.padLineH, { top: size / 2 }]} />
          <View style={[styles.padLineV, { left: size / 2 }]} />
          {size ? (
            <View
              style={[
                styles.padDot,
                { backgroundColor: wbCastColor({ whiteBalance, amberBlue, greenMagenta }, 190) },
                { width: cell * 1.4, height: cell * 1.4, borderRadius: cell, left: (amberBlue + 7) * cell + cell / 2 - cell * 0.7, top: (7 - greenMagenta) * cell + cell / 2 - cell * 0.7 },
              ]}
            />
          ) : null}
        </View>
        <Text style={styles.padAxis}>A</Text>
      </View>
      <Text style={styles.padAxis}>M</Text>
      <View style={styles.padFooter}>
        <Text style={styles.padValue}>
          A-B {amberBlue > 0 ? `A${amberBlue}` : amberBlue < 0 ? `B${-amberBlue}` : '0'} · G-M {greenMagenta > 0 ? `G${greenMagenta}` : greenMagenta < 0 ? `M${-greenMagenta}` : '0'}
        </Text>
        {amberBlue || greenMagenta ? (
          <Pressable hitSlop={8} onPress={() => (tick(), onChange(0, 0))}>
            <Text style={styles.reset}>초기화</Text>
          </Pressable>
        ) : null}
      </View>
    </View>
  );
}

const styles = StyleSheet.create({
  swatch: { overflow: 'hidden', flexDirection: 'row', borderWidth: StyleSheet.hairlineWidth, borderColor: 'rgba(255,255,255,0.2)' },
  stripRow: { paddingVertical: 8, gap: 6 },
  stripHead: { flexDirection: 'row', justifyContent: 'space-between' },
  stripLabel: { color: colors.text, fontSize: 15 },
  stripValue: { color: colors.textDim, fontSize: 15, fontVariant: ['tabular-nums'], fontWeight: '600' },
  stripValueWrap: { flexDirection: 'row', alignItems: 'center', gap: 4 },
  slider: { height: 44, justifyContent: 'center' }, // 44pt touch target
  track: { position: 'absolute', height: 6, borderRadius: 3, backgroundColor: colors.raised },
  trackFill: { position: 'absolute', height: 6, borderRadius: 3, backgroundColor: colors.accent },
  tick: { position: 'absolute', width: 3, height: 3, borderRadius: 1.5, backgroundColor: 'rgba(235,235,245,0.35)' },
  tickZero: { position: 'absolute', width: 2, height: 14, borderRadius: 1, backgroundColor: 'rgba(235,235,245,0.6)' },
  thumb: {
    position: 'absolute',
    width: THUMB,
    height: THUMB,
    borderRadius: THUMB / 2,
    backgroundColor: '#fff',
    shadowColor: '#000',
    shadowOpacity: 0.35,
    shadowRadius: 4,
    shadowOffset: { width: 0, height: 2 },
  },
  thumbActive: { transform: [{ scale: 1.12 }] },
  segmented: { flexDirection: 'row', backgroundColor: colors.raised, borderRadius: 9, padding: 2, marginVertical: 6 },
  segment: { flex: 1, height: 32, borderRadius: 7, alignItems: 'center', justifyContent: 'center', paddingHorizontal: 4 },
  segmentSelected: { backgroundColor: colors.accent },
  segmentText: { color: colors.text, fontSize: 13, fontWeight: '600' },
  segmentTextSelected: { color: '#000' },
  grid: { flexDirection: 'row', flexWrap: 'wrap', gap: 6, paddingVertical: 8 },
  tile: {
    flexDirection: 'row',
    alignItems: 'center',
    gap: 6,
    height: 40,
    paddingHorizontal: 8,
    borderRadius: 9,
    backgroundColor: colors.raised,
    borderWidth: 1.5,
    borderColor: 'transparent',
  },
  tileSelected: { borderColor: colors.accent },
  tileText: { color: colors.text, fontSize: 13, fontWeight: '600', flexShrink: 1 },
  disabled: { opacity: 0.4 },
  padWrap: { alignItems: 'center', paddingVertical: 8, gap: 4 },
  padRow: { flexDirection: 'row', alignItems: 'center', gap: 8 },
  pad: { width: 210, height: 210, backgroundColor: '#3a3a3c', borderRadius: 10, borderCurve: 'continuous', overflow: 'hidden' },
  padAB: { experimental_backgroundImage: 'linear-gradient(90deg, rgba(64,120,255,0.8), rgba(64,64,64,0) 50%, rgba(255,166,40,0.8))' },
  padGM: { experimental_backgroundImage: 'linear-gradient(180deg, rgba(60,220,100,0.65), rgba(64,64,64,0) 50%, rgba(240,70,210,0.65))' },
  padLineH: { position: 'absolute', left: 0, right: 0, height: StyleSheet.hairlineWidth, backgroundColor: 'rgba(255,255,255,0.35)' },
  padLineV: { position: 'absolute', top: 0, bottom: 0, width: StyleSheet.hairlineWidth, backgroundColor: 'rgba(255,255,255,0.35)' },
  padDot: { position: 'absolute', borderWidth: 2.5, borderColor: '#fff', shadowColor: '#000', shadowOpacity: 0.4, shadowRadius: 3, shadowOffset: { width: 0, height: 1 } },
  padAxis: { color: colors.textDim, fontSize: 12, fontWeight: '700', width: 12, textAlign: 'center' },
  padFooter: { flexDirection: 'row', gap: 14, alignItems: 'center' },
  padValue: { color: colors.text, fontSize: 13, fontVariant: ['tabular-nums'] },
  reset: { color: colors.accent, fontSize: 13, fontWeight: '600' },
});
