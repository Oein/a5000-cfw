import type { ComponentProps } from 'react';
import type { Stack } from 'expo-router';

import { colors } from '@/lib/theme';

type Options = NonNullable<ComponentProps<typeof Stack>['screenOptions']>;

/**
 * iOS-style headers: large title that collapses on scroll. The bar is opaque (same black as the
 * screen, so it looks the same): a transparent bar relies on the list picking up the header inset,
 * and when it didn't (after a reload, a list wrapped in a View) the title and search field were
 * drawn over the content.
 */
export const largeTitleOptions: Options = {
  headerLargeTitle: true,
  headerTransparent: false,
  headerStyle: { backgroundColor: colors.background },
  headerLargeTitleShadowVisible: false,
  headerShadowVisible: false,
  headerTintColor: colors.accent,
  headerTitleStyle: { color: colors.text },
  headerLargeTitleStyle: { color: colors.text },
  contentStyle: { backgroundColor: colors.background },
};
