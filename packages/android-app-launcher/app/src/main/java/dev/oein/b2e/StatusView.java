package dev.oein.b2e;

import java.util.ArrayList;
import java.util.List;

/**
 * What the screen says, in Korean, from a CamState: one headline (the state now), one line (what to
 * do next), a few rows with a coloured mark, the last result and the keys. Pure Java, tested on the
 * host by StatusViewTest. The camera's Korean font has no check marks, so the state is a colour and a word.
 */
final class StatusView {
    static final int OK = 0xFF4CD964, BUSY = 0xFFFFCC33, BAD = 0xFFFF5B50, OFF = 0xFF8A8A8A;

    enum Phase { IDLE, POSTED, ARMED }

    static final class Row {
        final int color;
        final String name, value;
        Row(int color, String name, String value) { this.color = color; this.name = name; this.value = value; }
    }

    int color = OFF;
    String headline = "확인 중";
    String next = "카드를 읽고 있습니다";
    final List<Row> rows = new ArrayList<Row>();
    String last = "";
    String keys = "[MENU] 닫기";

    /** @param s null while the card is being read   @param message a problem to show instead of the next step, or "" */
    static StatusView of(CamState s, Phase phase, boolean usbOnly, String message) {
        StatusView v = new StatusView();
        if (s == null) return v;
        v.rows(s);
        v.last(s);
        if (phase == Phase.ARMED) {
            v.color = BUSY;
            v.headline = "시작 준비 완료";
            v.next = "반셔터를 누르면 시작합니다";
            v.keys = "[반셔터] 시작    [다른 버튼] 취소";
            v.last = usbOnly ? "USB 채널만 켭니다. 카메라는 순정 그대로입니다."
                    : "촬영 화면에서 약 15초 걸립니다.";
            return v;
        }
        if (phase == Phase.POSTED) {
            v.color = BUSY;
            v.headline = "준비 중";
            v.next = "잠시만 기다려 주세요";
            v.keys = "";
            return v;
        }
        v.idle(s);
        if (message != null && message.length() > 0) { v.color = BAD; v.next = message; }
        return v;
    }

    private void idle(CamState s) {
        boolean canStart = s.canStart(), usb = s.canStartUsbOnly();
        if (s.launcherBusy) {
            set(BUSY, "로딩 중", progressText(s.launchStage));
        } else if (s.guardLoaded && !s.guardActive) {
            set(BAD, "시작 실패", "카메라를 껐다 켠 뒤 다시 여세요");
        } else if (s.guardActive && !s.guardOwnsCard) {
            set(BAD, "카드 연결 끊김", "지금부터 바꾼 설정은 저장되지 않습니다. 껐다 켜세요");
        } else if (s.guardActive && "AWAY".equals(s.guardState)) {
            set(BAD, "카드가 빠졌습니다", "2분 안에 같은 카드를 다시 넣으세요");
        } else if (s.guardActive && s.uiRunning) {
            if (s.resyncDone || !s.resyncPayload) set(OK, "실행 중", "MENU로 닫고 사용하세요");
            else set(BUSY, "실행 중 (설정 적용 대기)", "촬영 화면으로 가면 끝납니다");
        } else if (s.guardActive) {
            set(BUSY, "일부만 실행됨", s.uiStopped ? "껐다 켠 뒤 다시 시작하세요" : "가운데 버튼으로 마저 시작하세요");
        } else if (!s.cardPresent) {
            set(BAD, "카드 없음", "카드를 넣고 다시 여세요");
        } else if (!s.payloadOk) {
            set(BAD, "시작할 수 없음", s.payloadDetail);
        } else if (s.rootProblem != null) {
            set(BAD, "시작할 수 없음", "이 카메라에서 실행 권한을 얻지 못했습니다");
        } else if (s.usbMode == null) {
            set(OFF, "확인 중", "USB 설정을 읽고 있습니다");
        } else if (!s.usbModeOk) {
            set(BAD, "시작할 수 없음", "USB 연결 설정을 MTP로 바꾸세요");
        } else {
            set(OFF, s.uiRunning ? "우리 UI만 실행 중" : "꺼져 있음 (순정)", "가운데 버튼을 누르세요");
        }
        StringBuilder k = new StringBuilder();
        if (canStart) k.append(s.guardActive ? "[가운데] 다시 확인    " : "[가운데] 시작    ");
        if (usb) k.append("[아래] USB 채널만    ");
        keys = k.append("[MENU] 닫기").toString();
    }

    static String progressText(String stage) {
        if ("1/4 card".equals(stage)) return "1/4 카드 확인 중";
        if ("2/4 guard".equals(stage)) return "2/4 emuNAND 시작 중";
        if ("3/4 settings".equals(stage)) return "3/4 설정 불러오는 중";
        if ("3/4 wait".equals(stage) || "4/4 wait".equals(stage)) return "촬영 화면에서 설정을 불러옵니다";
        if ("4/4 ui".equals(stage)) return "4/4 커스텀 UI 로딩 중";
        return "끝날 때까지 기다려 주세요";
    }

    private void rows(CamState s) {
        rows.add(!s.cardPresent ? new Row(BAD, "카드", "없음")
                : s.payloadOk ? new Row(OK, "카드", "정상") : new Row(BAD, "카드", "파일 문제"));
        rows.add(s.usbMode == null ? new Row(OFF, "USB 설정", "읽는 중")
                : new Row(s.usbModeOk ? OK : BAD, "USB 설정", s.usbMode));
        boolean guardStarting = s.launcherBusy && "2/4 guard".equals(s.launchStage)
                && (!s.lastThisBoot || s.lastExit <= 0 || s.lastExit == 5);
        if (s.guardLoaded && !s.guardActive && guardStarting) {
            rows.add(new Row(BUSY, "emuNAND", "시작 중"));
        } else {
            rows.add(s.guardActive ? new Row(s.guardOwnsCard ? OK : BAD, "emuNAND", s.guardOwnsCard ? "켜짐" : "카드 끊김")
                    : new Row(s.guardLoaded ? BAD : OFF, "emuNAND", s.guardLoaded ? "실패" : "꺼짐"));
        }
        rows.add(s.uiRunning ? new Row(OK, "우리 UI", "로딩됨")
                : s.launcherBusy ? new Row(BUSY, "우리 UI", "로딩 중")
                : new Row(OFF, "우리 UI", s.uiStopped ? "종료됨" : "로딩 안 됨"));
    }

    private void last(CamState s) {
        if (s.lastExit < 0) return;
        last = (s.lastThisBoot ? "이번 결과: " : "지난 실행: ") + exitText(s.lastExit);
        if (s.lastExit != 0 && s.lastExit != 5 && s.lastReason != null) {
            String r = s.lastReason;
            last += "\n" + (r.length() > 110 ? r.substring(0, 107) + "..." : r);     // the launcher's own line, for diagnosis
        }
    }

    static String exitText(int code) {
        switch (code) {
            case 0: return "정상";
            case 1: return "시작 실패, 순정 유지";
            case 2: return "시작 도중 실패. 껐다 켜세요";
            case 3: return "우리 UI 로딩 실패";
            case 4: return "설정 적용 실패. 순정 메뉴에서 설정을 바꾸지 마세요";
            case 5: return "정상 (설정 적용은 촬영 화면에서 완료)";
            default: return "알 수 없는 결과 (" + code + ")";
        }
    }

    private void set(int c, String h, String n) { color = c; headline = h; next = n; }
}
