import React, { useEffect, useRef, useState } from 'react';
import { View, Text } from '@ray-js/ray';
import { NavBar, Slider, Button, Switch, Icon } from '@ray-js/smart-ui';
import { useProps, useActions, useDevInfo } from '@ray-js/panel-sdk';
import { isOfflinePreview } from '@/devices';
import { DP_CODES } from '@/config/dpCodes';
import { t } from '@/i18n';
import styles from './index.module.less';
import Bolt from '@tuya-miniapp/icons/dist/svg/Bolt';
import Sun from '@tuya-miniapp/icons/dist/svg/Sun';
import Setting from '@tuya-miniapp/icons/dist/svg/Setting';
import Drop from '@tuya-miniapp/icons/dist/svg/Drop';
import SpeakerMute from '@tuya-miniapp/icons/dist/svg/SpeakerMute';
import SpeakerWaveLow from '@tuya-miniapp/icons/dist/svg/SpeakerWaveLow';
import SpeakerWaveLoud from '@tuya-miniapp/icons/dist/svg/SpeakerWaveLoud';

declare const ty: any;

const PREVIEW_MODE = isOfflinePreview();

const BRIGHTNESS_PRESETS = [
  { key: 'control.presetLow' as const, value: 25 },
  { key: 'control.presetMid' as const, value: 60 },
  { key: 'control.presetHigh' as const, value: 100 },
];

const VOLUME_PRESETS = [
  { key: 'control.volMute' as const, value: 0 },
  { key: 'control.volQuiet' as const, value: 40 },
  { key: 'control.volNormal' as const, value: 70 },
  { key: 'control.volLoud' as const, value: 100 },
];

export default function Home() {
  const devInfo = useDevInfo() as Record<string, any>;
  const actions = useActions() as Record<string, { set: (v: any) => Promise<boolean> }>;

  const brightnessVal = useProps((p) => p[DP_CODES.BRIGHTNESS] as number | undefined);
  const volumeVal = useProps((p) => p[DP_CODES.VOLUME] as number | undefined);
  const sleepMode = useProps((p) => p[DP_CODES.SLEEP_MODE] as boolean | undefined);
  const batteryPct = useProps((p) => p[DP_CODES.BATTERY_PCT] as number | undefined);
  const fishCount = useProps((p) => p[DP_CODES.FISH_COUNT] as number | undefined);

  const [feeding, setFeeding] = useState(false);
  const feedTimerRef = useRef<ReturnType<typeof setTimeout> | null>(null);
  const lastVolumeRef = useRef<number>(60);

  useEffect(() => {
    return () => {
      if (feedTimerRef.current) {
        clearTimeout(feedTimerRef.current);
      }
    };
  }, []);

  const deviceName = PREVIEW_MODE ? t('app.title') : (devInfo?.name || t('app.title'));
  const isOnline = PREVIEW_MODE ? true : !!devInfo?.isOnline;

  const brightness = typeof brightnessVal === 'number' ? Math.max(5, Math.min(100, brightnessVal)) : 80;
  const volume = typeof volumeVal === 'number' ? Math.max(0, Math.min(100, volumeVal)) : 60;
  const volumeIcon = volume === 0 ? SpeakerMute : volume <= 50 ? SpeakerWaveLow : SpeakerWaveLoud;
  const asleep = !!sleepMode;
  const battery = typeof batteryPct === 'number' ? Math.max(0, Math.min(100, batteryPct)) : (PREVIEW_MODE ? 82 : 0);
  const fish = typeof fishCount === 'number' ? fishCount : (PREVIEW_MODE ? 2 : 0);

  const statusText = PREVIEW_MODE
    ? t('status.preview')
    : isOnline
      ? t('status.online')
      : t('status.offline');

  const handleFeed = async () => {
    if (feeding) return;
    setFeeding(true);
    try {
      await actions[DP_CODES.FEED]?.set(true);
      if (typeof ty !== 'undefined' && ty.showToast) {
        ty.showToast({ title: t('hero.fedToast'), icon: 'success' });
      }
    } catch {
      if (typeof ty !== 'undefined' && ty.showToast) {
        ty.showToast({ title: t('hero.feedError'), icon: 'error' });
      }
    } finally {
      if (feedTimerRef.current) clearTimeout(feedTimerRef.current);
      feedTimerRef.current = setTimeout(() => {
        setFeeding(false);
      }, 1200);
    }
  };

  const handleBrightnessChange = (val: number) => {
    const clamped = Math.max(5, Math.min(100, Math.round(val)));
    actions[DP_CODES.BRIGHTNESS]?.set(clamped);
  };

  const handleVolumeChange = (val: number) => {
    const clamped = Math.max(0, Math.min(100, Math.round(val)));
    if (clamped > 0) {
      lastVolumeRef.current = clamped;
    }
    actions[DP_CODES.VOLUME]?.set(clamped);
  };

  const handleToggleMute = () => {
    if (volume > 0) {
      lastVolumeRef.current = volume;
      handleVolumeChange(0);
    } else {
      handleVolumeChange(lastVolumeRef.current || 60);
    }
  };

  const handleSleepToggle = async (event: boolean | { detail?: boolean }) => {
    const next = typeof event === 'boolean' ? event : Boolean(event?.detail);
    try {
      await actions[DP_CODES.SLEEP_MODE]?.set(next);
    } catch {
      if (typeof ty !== 'undefined' && ty.showToast) {
        ty.showToast({ title: t('control.sleepError'), icon: 'error' });
      }
    }
  };

  return (
    <View className={styles.page}>
      <NavBar
        leftText={deviceName}
        leftTextType="home"
        border={false}
        safeAreaInsetTop
        background="transparent"
      />

      <View className={styles.container}>
        <View className={`${styles.heroCard} ${asleep ? styles.heroCardSleep : ''}`}>
          <View className={styles.heroBubbleLg} />
          <View className={styles.heroBubbleSm} />

          <View className={styles.heroTop}>
            <View className={styles.heroTitleGroup}>
              <Text className={styles.heroTitle}>{deviceName}</Text>
              <Text className={styles.heroSubtitle}>{t('hero.subtitle')}</Text>
            </View>
            <View className={styles.statusPill}>
              <View
                className={`${styles.statusDot} ${
                  PREVIEW_MODE ? styles.statusDotPreview : !isOnline ? styles.statusDotOffline : ''
                }`}
              />
              <Text className={styles.statusText}>{statusText}</Text>
            </View>
          </View>

          <View className={styles.statGrid}>
            <View className={styles.statTile}>
              <View className={styles.statIconWrap}>
                <Icon name={Drop} size="32rpx" color="#bae6fd" />
              </View>
              <View className={styles.statTextGroup}>
                <Text className={styles.statValue}>{fish}</Text>
                <Text className={styles.statLabel}>{t('hero.fish')}</Text>
              </View>
            </View>

            <View className={styles.statTile}>
              <View className={styles.statIconWrap}>
                <Icon name={Bolt} size="32rpx" color={battery <= 20 ? '#fca5a5' : '#86efac'} />
              </View>
              <View className={styles.statTextGroup}>
                <Text className={styles.statValue}>{battery}%</Text>
                <Text className={styles.statLabel}>{t('hero.battery')}</Text>
              </View>
            </View>
          </View>

          <View className={styles.heroAction}>
            <Button
              type="primary"
              block
              round
              color="#0ea5e9"
              loading={feeding}
              disabled={!PREVIEW_MODE && !isOnline}
              onClick={handleFeed}
            >
              {feeding ? t('hero.feeding') : t('hero.feedBtn')}
            </Button>
          </View>
        </View>

        <View className={styles.controlsWrap}>
          <View className={styles.sectionHeader}>
            <View className={styles.sectionAccent} />
            <Text className={styles.sectionTitle}>{t('section.display')}</Text>
          </View>

          <View className={styles.card}>
            <View className={styles.cardHeader}>
              <View className={styles.cardIcon}>
                <Icon name={Sun} size="36rpx" color="#0ea5e9" />
              </View>
              <View className={styles.cardMetaGroup}>
                <Text className={styles.cardTitle}>{t('control.brightness')}</Text>
                <Text className={styles.cardHint}>{t('control.brightnessHint')}</Text>
              </View>
              <Text className={styles.brightnessValue}>{brightness}%</Text>
            </View>

            <View className={styles.sliderWrap}>
              <Slider
                value={brightness}
                min={5}
                max={100}
                step={5}
                maxTrackHeight="8px"
                maxTrackColor="rgba(148, 163, 184, 0.28)"
                minTrackHeight="8px"
                minTrackColor="#0ea5e9"
                thumbWidth="24px"
                thumbHeight="24px"
                thumbColor="#ffffff"
                thumbBoxShadowStyle="0 4px 12px rgba(2,132,199,0.28)"
                onAfterChange={handleBrightnessChange}
              />
            </View>

            <View className={styles.presetRow}>
              {BRIGHTNESS_PRESETS.map((preset) => {
                const active = Math.abs(brightness - preset.value) <= 5;
                return (
                  <View
                    key={preset.value}
                    className={`${styles.presetBtn} ${active ? styles.presetBtnActive : ''}`}
                    onClick={() => handleBrightnessChange(preset.value)}
                  >
                    <Text className={`${styles.presetText} ${active ? styles.presetTextActive : ''}`}>
                      {t(preset.key)} · {preset.value}%
                    </Text>
                  </View>
                );
              })}
            </View>
          </View>

          <View className={styles.card}>
            <View className={styles.cardHeader}>
              <View className={styles.cardIcon} onClick={handleToggleMute}>
                <Icon
                  name={volumeIcon}
                  size="36rpx"
                  color={volume === 0 ? '#94a3b8' : '#0ea5e9'}
                />
              </View>
              <View className={styles.cardMetaGroup}>
                <Text className={styles.cardTitle}>{t('control.volume')}</Text>
                <Text className={styles.cardHint}>{t('control.volumeHint')}</Text>
              </View>
              <Text className={styles.brightnessValue}>
                {volume === 0 ? t('control.volumeMuted') : `${volume}%`}
              </Text>
            </View>

            <View className={styles.sliderWrap}>
              <Slider
                value={volume}
                min={0}
                max={100}
                step={5}
                maxTrackHeight="8px"
                maxTrackColor="rgba(148, 163, 184, 0.28)"
                minTrackHeight="8px"
                minTrackColor="#0ea5e9"
                thumbWidth="24px"
                thumbHeight="24px"
                thumbColor="#ffffff"
                thumbBoxShadowStyle="0 4px 12px rgba(2,132,199,0.28)"
                onAfterChange={handleVolumeChange}
              />
            </View>

            <View className={styles.presetRow}>
              {VOLUME_PRESETS.map((preset) => {
                const active =
                  preset.value === 0 ? volume === 0 : volume > 0 && Math.abs(volume - preset.value) <= 5;
                return (
                  <View
                    key={preset.value}
                    className={`${styles.presetBtn} ${active ? styles.presetBtnActive : ''}`}
                    onClick={() => handleVolumeChange(preset.value)}
                  >
                    <Text className={`${styles.presetText} ${active ? styles.presetTextActive : ''}`}>
                      {t(preset.key)}
                    </Text>
                  </View>
                );
              })}
            </View>
          </View>

          <View className={styles.card}>
            <View className={styles.cardHeader}>
              <View className={styles.cardIcon}>
                <Icon name={Setting} size="36rpx" color="#0ea5e9" />
              </View>
              <View className={styles.cardMetaGroup}>
                <Text className={styles.cardTitle}>{t('control.sleep')}</Text>
                <Text className={styles.cardHint}>
                  {asleep ? t('control.sleepOn') : t('control.sleepOff')}
                </Text>
              </View>
              <Switch
                checked={asleep}
                disabled={!PREVIEW_MODE && !isOnline}
                activeColor="#0ea5e9"
                inactiveColor="rgba(148, 163, 184, 0.35)"
                onChange={handleSleepToggle}
              />
            </View>
          </View>
        </View>
      </View>
    </View>
  );
}
