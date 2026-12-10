#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
piGui 的多语言表（唯一维护点）。

  python tools/gen_i18n.py            # 生成 res/i18n/<代码>.txt
  python tools/gen_i18n.py --check    # 只检查：代码里用到的 key 有没有都在这儿
  python tools/gen_i18n.py --apply    # 一次性迁移：把代码里的中文原文换成英文 key

约定：**代码里写的英文就是 key**（T("Open")），zh/ja/ko/... 的表把 key 映射成本地文案。
缺一条翻译就显示英文原文，所以加文案不会先把别的语言弄坏。
en 不生成文件（key 本身就是英文）。

格式：KEYS 里每条 = (英文key, zh, ja, ko, de, fr, es, ru)。
译文里的换行写 \n（生成时保持一行一条）。
"""
import io
import os
import re
import sys
from string import ascii_letters

LANGS = ["zh", "ja", "ko", "de", "fr", "es", "ru"]
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = [os.path.join(ROOT, "src", f) for f in
       ["app.c", "chat.c", "pi.c", "util.c", "sessions.c", "clip.c"]]

# (key, zh, ja, ko, de, fr, es, ru)
KEYS = [
    # ---------- 左边竖栏 / 按钮 ----------
                ("Stop", "停止", "停止", "중지", "Stopp", "Arrêter", "Detener", "Стоп"),
    ("Send", "发送", "送信", "전송", "Senden", "Envoyer", "Enviar", "Отправить"),
    ("Attach", "附件", "添付", "첨부", "Anhang", "Joindre", "Adjuntar", "Файл"),
    ("Clear", "清除", "クリア", "지우기", "Löschen", "Effacer", "Borrar", "Очистить"),
    ("Model", "模型", "モデル", "모델", "Modell", "Modèle", "Modelo", "Модель"),
    ("Thinking", "思考", "推論", "사고", "Denken", "Raisonnement", "Razonar", "Размышление"),
    ("Thinking level", "思考等级", "推論レベル", "사고 수준", "Denkstufe", "Niveau de raisonnement",
     "Nivel de razonamiento", "Уровень размышления"),
    ("Model (%d)", "模型（%d）", "モデル（%d）", "모델 (%d)", "Modell (%d)", "Modèle (%d)",
     "Modelo (%d)", "Модель (%d)"),

    # ---------- 侧栏 ----------
    ("Sessions", "会话", "セッション", "세션", "Sitzungen", "Sessions", "Sesiones", "Сессии"),
    ("Filter sessions…", "过滤会话…", "セッションを絞り込み…", "세션 필터…", "Sitzungen filtern…",
     "Filtrer les sessions…", "Filtrar sesiones…", "Фильтр сессий…"),
    ("Filter…", "过滤…", "絞り込み…", "필터…", "Filtern…", "Filtre…", "Filtrar…", "Фильтр…"),
    ("No session open", "未打开会话", "セッションを開いていません", "세션 없음",
     "Keine Sitzung geöffnet", "Aucune session ouverte", "Ninguna sesión abierta",
     "Сессия не открыта"),
    ("(untitled session)", "(无标题会话)", "(無題)", "(제목 없음)", "(ohne Titel)", "(sans titre)",
     "(sin título)", "(без названия)"),
    ("(no sessions)", "（无会话）", "（セッションなし）", "(세션 없음)", "(keine Sitzungen)",
     "(aucune session)", "(sin sesiones)", "(нет сессий)"),
    ("(added)", "（手动添加）", "（手动加入）", "(수동 추가)", "(hinzugefügt)", "(ajoutée)",
     "(añadido)", "(добавлено)"),
    ("running", "运行中", "実行中", "실행 중", "läuft", "en cours", "en ejecución", "выполняется"),
    ("idle", "空闲", "待機", "대기", "bereit", "inactif", "inactivo", "ожидание"),
    ("%d projects · %d sessions%s", "%d 个项目 · %d 个会话%s", "プロジェクト %d 件 · セッション %d 件%s",
     "프로젝트 %d개 · 세션 %d개%s", "%d Projekte · %d Sitzungen%s", "%d projets · %d sessions%s",
     "%d proyectos · %d sesiones%s", "Проектов: %d · Сессий: %d%s"),
    ("%d background sessions running", "后台 %d 个会话在跑", "バックグラウンドで %d 件実行中",
     "백그라운드 세션 %d개 실행 중", "%d Sitzungen laufen im Hintergrund",
     "%d sessions en arrière-plan", "%d sesiones en segundo plano", "Фоновых сессий: %d"),
    ("Back to bottom", "回到底部", "最下部へ", "맨 아래로", "Zum Ende", "Aller en bas", "Ir abajo",
     "Вниз"),

    # ---------- 顶栏状态 ----------
    ("· not connected", "· 未连接", "· 未接続", "· 미연결", "· nicht verbunden", "· non connecté",
     "· no conectado", "· нет соединения"),
    ("· ready", "· 就绪", "· 準備完了", "· 준비", "· bereit", "· prêt", "· listo", "· готово"),
    ("· working", "· 工作中", "· 作業中", "· 작업 중", "· arbeitet", "· en cours", "· trabajando",
     "· работает"),
    ("· stopped", "· 已停止", "· 停止済み", "· 중지됨", "· gestoppt", "· arrêté", "· detenido",
     "· остановлено"),
    ("· disconnected", "· 已断开", "· 切断済み", "· 연결 끊김", "· getrennt", "· déconnecté",
     "· desconectado", "· отключено"),
    ("· starting", "· 启动中", "· 起動中", "· 시작 중", "· startet", "· démarrage", "· iniciando",
     "· запуск"),
    ("· start failed", "· 启动失败", "· 起動失敗", "· 시작 실패", "· Start fehlgeschlagen",
     "· échec du démarrage", "· fallo al iniciar", "· сбой запуска"),
    ("· opening session…", "· 打开会话…", "· セッションを開いています…", "· 세션 여는 중…",
     "· Sitzung wird geöffnet…", "· ouverture de la session…", "· abriendo sesión…",
     "· открываю сессию…"),
    ("· stopping…", "· 停止中…", "· 停止中…", "· 중지 중…", "· wird gestoppt…",
     "· arrêt en cours…", "· deteniendo…", "· останавливаю…"),
    ("running…", "运行中…", "実行中…", "실행 중…", "läuft…", "en cours…", "en ejecución…",
     "выполняется…"),
    ("running · %d queued", "运行中 · 排队 %d", "実行中 · キュー %d 件", "실행 중 · 대기 %d개",
     "läuft · %d in Warteschlange", "en cours · %d en file", "en ejecución · %d en cola",
     "выполняется · %d в очереди"),
    ("%d commands", "%d 条命令", "コマンド %d 件", "명령 %d개", "%d Befehle", "%d commandes",
     "%d comandos", "Команд: %d"),
    ("context %.0f%% (%.0fk/%.0fk)", "上下文 %.0f%% (%.0fk/%.0fk)", "コンテキスト %.0f%% (%.0fk/%.0fk)",
     "컨텍스트 %.0f%% (%.0fk/%.0fk)", "Kontext %.0f%% (%.0fk/%.0fk)", "Contexte %.0f%% (%.0fk/%.0fk)",
     "Contexto %.0f%% (%.0fk/%.0fk)", "Контекст %.0f%% (%.0fk/%.0fk)"),
    ("total %.0fk", "累计 %.0fk", "累計 %.0fk", "누적 %.0fk", "Gesamt %.0fk", "Total %.0fk",
     "Total %.0fk", "Всего %.0fk"),

    # ---------- 输入区 ----------
    ("Type a message  ·  Enter sends  ·  Shift+Enter newline",
     "输入消息  ·  Enter 发送  ·  Shift+Enter 换行",
     "メッセージを入力  ·  Enter 送信  ·  Shift+Enter 改行",
     "메시지 입력  ·  Enter 전송  ·  Shift+Enter 줄바꿈",
     "Nachricht eingeben  ·  Enter sendet  ·  Shift+Enter neue Zeile",
     "Saisir un message  ·  Enter envoie  ·  Shift+Enter saut de ligne",
     "Escribir un mensaje  ·  Enter envía  ·  Shift+Enter salto de línea",
     "Введите сообщение  ·  Enter отправить  ·  Shift+Enter перенос"),
    ("[image]", "[图片]", "[画像]", "[이미지]", "[Bild]", "[image]", "[imagen]", "[рис.]"),
    ("Attachments %d:", "附件 %d：", "添付 %d 件:", "첨부 %d개:", "Anhänge %d:", "Pièces jointes %d :",
     "Adjuntos %d:", "Вложения %d:"),
    ("(only the paths go to pi; pi reads them itself)", "（只把路径交给 pi，pi 自己用工具读）",
     "（パスだけを pi に渡します。pi がツールで読みます）", "(경로만 pi 에 전달, pi 가 도구로 읽습니다)",
     "(nur die Pfade werden an pi übergeben; pi liest sie selbst)",
     "(seuls les chemins sont transmis à pi ; pi les lit lui-même)",
     "(solo se entregan rutas a pi; pi las lee con sus herramientas)",
     "(передаются только пути; pi читает их сам)"),
    ("Attachments (read these files with tools):", "附件（请用工具读这些文件）：",
     "添付（ツールでこれらのファイルを読んでください）:", "첨부 (도구로 이 파일들을 읽어 주세요):",
     "Anhänge (diese Dateien bitte mit Tools lesen):",
     "Pièces jointes (lisez ces fichiers avec les outils) :", "Adjuntos (lea estos archivos con herramientas):",
     "Вложения (прочитайте эти файлы инструментами):"),
    ("(empty message)", "（空消息）", "（空のメッセージ）", "(빈 메시지)", "(leere Nachricht)",
     "(message vide)", "(mensaje vacío)", "(пустое сообщение)"),
    ("At most 8 attachments", "附件最多 8 个", "添付は最大 8 件", "첨부는 최대 8개",
     "Höchstens 8 Anhänge", "8 pièces jointes au maximum", "Máximo 8 adjuntos",
     "Не больше 8 вложений"),
    ("pi is not running; cannot send", "pi 未运行，无法发送", "pi が起動していないため送信できません",
     "pi 가 실행 중이 아니라 전송할 수 없습니다", "pi läuft nicht; Senden nicht möglich",
     "pi n'est pas lancé ; envoi impossible", "pi no está en ejecución; no se puede enviar",
     "pi не запущен; отправка невозможна"),
    ("Send failed", "发送失败", "送信に失敗しました", "전송 실패", "Senden fehlgeschlagen",
     "Échec de l'envoi", "Error al enviar", "Отправка не удалась"),

    # ---------- 会话区里的系统提示 ----------
    ("Queued: starts after the current turn", "已排队：当前这轮结束后自动开始",
     "キューに入りました：現在のターンの後に自動開始", "대기열에 추가됨: 현재 턴이 끝나면 자동 시작",
     "Eingereiht: startet nach dem laufenden Durchgang",
     "Placé en file : démarrera après le tour en cours", "En cola: comenzará tras el turno actual",
     "В очереди: начнётся после текущего хода"),
    ("Session switch cancelled by an extension", "会话切换被扩展取消",
     "拡張によりセッション切り替えが取り消されました", "확장 프로그램이 세션 전환을 취소했습니다",
     "Sitzungswechsel von einer Extension abgebrochen",
     "Changement de session annulé par une extension",
     "Cambio de sesión cancelado por una extensión", "Переключение сессий отменено расширением"),
    ("Compacting context…", "正在压缩上下文…", "コンテキストを圧縮中…", "컨텍스트 압축 중…",
     "Kontext wird verdichtet…", "Compression du contexte…", "Compactando contexto…",
     "Сжимаю контекст…"),
    ("Compaction cancelled", "压缩已取消", "圧縮は取り消されました", "압축이 취소되었습니다",
     "Verdichtung abgebrochen", "Compression annulée", "Compactación cancelada", "Сжатие отменено"),
    ("Compacted context: %dk -> about %dk", "已压缩上下文：%dk -> 约 %dk",
     "コンテキストを圧縮しました：%dk -> 約 %dk", "컨텍스트 압축: %dk -> 약 %dk",
     "Kontext verdichtet: %dk -> ca. %dk", "Contexte compressé : %dk -> env. %dk",
     "Contexto compactado: %dk -> aprox. %dk", "Контекст сжат: %dk -> около %dk"),
    ("unknown error", "未知错误", "不明なエラー", "알 수 없는 오류", "unbekannter Fehler",
     "erreur inconnue", "error desconocido", "неизвестная ошибка"),
    ("Compaction failed: %s", "压缩失败：%s", "圧縮に失敗しました: %s", "압축 실패: %s",
     "Verdichtung fehlgeschlagen: %s", "Échec de la compression : %s", "Error al compactar: %s",
     "Сбой сжатия: %s"),
    ("Auto retry %d/%d: %s", "自动重试 %d/%d：%s", "自動リトライ %d/%d: %s", "자동 재시도 %d/%d: %s",
     "Automatischer Versuch %d/%d: %s", "Nouvelle tentative %d/%d : %s", "Reintento automático %d/%d: %s",
     "Автоповтор %d/%d: %s"),
    ("Retry succeeded", "重试成功", "リトライ成功", "재시도 성공", "Wiederholung erfolgreich",
     "Nouvelle tentative réussie", "Reintento correcto", "Повтор удался"),
    ("Retry failed", "重试失败", "リトライ失敗", "재시도 실패", "Wiederholung fehlgeschlagen",
     "Échec de la nouvelle tentative", "Reintento fallido", "Повтор не удался"),
    ("Extension error: %s", "扩展错误：%s", "拡張エラー: %s", "확장 오류: %s", "Extension-Fehler: %s",
     "Erreur d'extension : %s", "Error de extensión: %s", "Ошибка расширения: %s"),
    ("pi exited (code %d)", "pi 进程已退出（代码 %d）", "pi プロセスが終了しました（コード %d）",
     "pi 프로세스가 종료되었습니다 (코드 %d)", "pi hat beendet (Code %d)", "pi a quitté (code %d)",
     "pi terminó (código %d)", "pi завершился (код %d)"),
    ("Started pi in %s", "已在 %s 启动 pi", "%s で pi を起動しました", "%s 에서 pi 를 시작했습니다",
     "pi in %s gestartet", "pi démarré dans %s", "pi iniciado en %s", "pi запущен в %s"),
    ("Failed to start pi", "启动 pi 失败", "pi の起動に失敗しました", "pi 시작에 실패했습니다",
     "pi konnte nicht gestartet werden", "Échec du démarrage de pi", "No se pudo iniciar pi",
     "Не удалось запустить pi"),
    ("Failed to start the session process", "起新会话进程失败", "会话プロセスの起動に失敗しました",
     "세션 프로세스 시작에 실패했습니다", "Sitzungsprozess konnte nicht gestartet werden",
     "Échec du démarrage du processus de session", "No se pudo iniciar el proceso de sesión",
     "Не удалось запустить процесс сессии"),
    ("Already %d sessions running; stop one before starting another",
     "已经有 %d 个会话在跑，先停一个再开新的", "すでに %d 件のセッションが実行中です。先に一つ止めてください",
     "이미 %d 개 세션이 실행 중입니다. 하나를 먼저 중지하세요",
     "Es laufen bereits %d Sitzungen; zuerst eine beenden",
     "%d sessions déjà en cours ; arrimez-en une d'abord",
     "Ya hay %d sesiones en ejecución; detenga una primero",
     "Уже выполняется %d сессий; сначала остановите одну"),
    ("Too many sessions running at once (max 4): stop one first",
     "同时在跑的会话已经满了（4 个）：先停掉一个，或先点停止",
     "同時実行の上限（4 件）に達しました。先に一つ停止してください",
     "동시 실행 한도(4개)에 도달했습니다. 먼저 하나를 중지하세요",
     "Zu viele Sitzungen gleichzeitig (max. 4): zuerst eine beenden",
     "Trop de sessions en parallèle (max 4) : arrêtez-en une d'abord",
     "Demasiadas sesiones simultáneas (máx. 4): detenga una primero",
     "Слишком много сессий сразу (макс. 4): сначала остановите одну"),
    ("Pick a project folder first", "请先选择一个项目文件夹", "先にプロジェクトフォルダを選択してください",
     "먼저 프로젝트 폴더를 선택하세요", "Bitte zuerst einen Projektordner wählen",
     "Choisissez d'abord un dossier de projet", "Elija primero una carpeta de proyecto",
     "Сначала выберите папку проекта"),
    ("Model list not ready yet; try again in a moment", "模型列表尚未取得，请稍后再试",
     "モデル一覧はまだ未取得です。少し後に再試行してください", "모델 목록을 아직 받지 않았습니다. 잠시 후 다시 시도하세요",
     "Modeliste noch nicht bereit; bitte gleich erneut", "Liste des modèles pas encore prête ; réessayez",
     "Lista de modelos aún no preparada; reintente en un momento",
     "Список моделей ещё не готов; попробуйте позже"),
    ("This model has no thinking levels", "该模型没有可用的思考等级", "このモデルに推論レベルはありません",
     "이 모델에는 사용할 수 있는 사고 수준이 없습니다", "Dieses Modell hat keine Denkstufen",
     "Ce modèle n'a pas de niveaux de raisonnement", "Este modelo no tiene niveles de razonamiento",
     "У этой модели нет уровней размышления"),
    ("Background session finished: %s", "后台会话跑完了：%s", "バックグラウンドセッション完了: %s",
     "백그라운드 세션 완료: %s", "Sitzung im Hintergrund fertig: %s",
     "Session en arrière-plan terminée : %s", "Sesión en segundo plano terminada: %s",
     "Фоновая сессия завершена: %s"),
    ("Background session process exited: %s", "后台会话的进程退出了：%s",
     "バックグラウンドセッションのプロセスが終了しました: %s", "백그라운드 세션 프로세스가 종료되었습니다: %s",
     "Prozess der Hintergrund-Sitzung beendet: %s", "Processus de session en arrière-plan terminé : %s",
     "El proceso de la sesión en segundo plano terminó: %s", "Процесс фоновой сессии завершился: %s"),
    ("Extension request", "扩展请求", "拡張からの依頼", "확장 프로그램 요청", "Extension-Anfrage",
     "Demande d'extension", "Solicitud de extensión", "Запрос расширения"),
    ("(background session %s) %s", "（后台会话 %s）%s", "（バックグラウンドセッション %s）%s",
     "(백그라운드 세션 %s) %s", "(Hintergrund-Sitzung %s) %s", "(session en arrière-plan %s) %s",
     "(sesión en segundo plano %s) %s", "(фоновая сессия %s) %s"),
    ("Font size %d%% (screen DPI %d%%)", "字号 %d%%（屏幕 DPI %d%%）", "文字サイズ %d%%（画面 DPI %d%%）",
     "글자 크기 %d%% (화면 DPI %d%%)", "Schriftgröße %d%% (Bildschirm-DPI %d%%)",
     "Taille du texte %d%% (DPI écran %d%%)", "Tamaño de fuente %d%% (DPI de pantalla %d%%)",
     "Размер текста %d%% (DPI экрана %d%%)"),
    ("Font size reset: %d%% (screen DPI %d%%)", "字号已重置：%d%%（屏幕 DPI %d%%）",
     "文字サイズをリセット：%d%%（画面 DPI %d%%）", "글자 크기 초기화: %d%% (화면 DPI %d%%)",
     "Schriftgröße zurückgesetzt: %d%% (Bildschirm-DPI %d%%)", "Taille du texte réinitialisée : %d%% (DPI écran %d%%)",
     "Tamaño de fuente restablecido: %d%% (DPI de pantalla %d%%)",
     "Размер текста сброшен: %d%% (DPI экрана %d%%)"),
    ("Click the folder button (top of the left column) to pick a project folder, or the reload button to rescan sessions.",
     "点左侧最上面的文件夹按钮选一个项目文件夹，或点刷新按钮重扫会话。",
     "左カラム一番上のフォルダーボタンでプロジェクトフォルダーを選択、更新ボタンでセッションを再スキャンします。",
     "왼쪽 열 맨 위 폴더 버튼으로 프로젝트 폴더를 선택하고 새로 고침 버튼으로 세션을 다시 검색합니다.",
     "Klicken Sie oben links auf die Schaltfläche „Ordner“, um einen Projektordner zu wählen, oder auf „Aktualisieren“, um die Sitzungen neu einzulesen.",
     "Cliquez sur le bouton Dossier (en haut à gauche) pour choisir un dossier de projet, ou sur Actualiser pour rescanner les sessions.",
     "Haga clic en el botón Carpeta (arriba a la izquierda) para elegir una carpeta de proyecto, o en Actualizar para reescanear sesiones.",
     "Нажмите кнопку «Папка» (слева вверху), чтобы выбрать папку проекта, или «Обновить», чтобы пересканировать сессии."),
    ("New session", "新会话", "新しいセッション", "새 세션", "Neue Sitzung", "Nouvelle session",
     "Nueva sesión", "Новая сессия"),

    # ---------- 转录区标签（chat.c）----------
    ("Thinking…", "思考中…", "思考中…", "생각 중…", "Denke…", "Réflexion…", "Pensando…", "Думаю…"),
    ("Thought for %s", "已思考 %s", "%s 考えました", "%s 동안 생각했습니다", "Denkzeit %s",
     "Réflexion %s", "Razonó %s", "Думал %s"),
    ("Thinking process", "思考过程", "思考の内容", "사고 과정", "Denkverlauf", "Raisonnement",
     "Proceso de razonamiento", "Ход размышления"),
    ("Tool", "工具", "ツール", "도구", "Werkzeug", "Outil", "Herramienta", "Инструмент"),
    ("Input:", "输入:", "入力:", "입력:", "Eingabe:", "Entrée :", "Entrada:", "Ввод:"),
    ("Result:", "结果:", "結果:", "결과:", "Ergebnis:", "Résultat :", "Resultado:", "Результат:"),
    ("(no record)", "（无记录）", "（記録なし）", "(기록 없음)", "(kein Eintrag)",
     "(aucun enregistrement)", "(sin registro)", "(нет записей)"),
    ("… (truncated)", "…（已截断）", "…（省略）", "…(잘림)", "… (gekürzt)", "… (tronqué)",
     "… (truncado)", "… (обрезано)"),
    ("(%d earlier messages; scroll up to load them)",
     "（上面还有 %d 条更早的消息，继续往上滚可加载）", "（さらに %d 件の過去メッセージがあります。上に滚むと読み込みます）",
     "(이전 메시지 %d개, 위로 스크롤하면 불러옵니다)",
     "(%d frühere Meldungen; zum Laden nach oben scrollen)",
     "(%d messages plus anciens ; faites défiler vers le haut)",
     "(%d mensajes anteriores; desplace hacia arriba para cargarlos)",
     "(ещё %d ранних сообщений; прокрутите вверх)"),

    # ---------- 对话框 / 其它 ----------
    ("Confirm", "确认", "確認", "확인", "Bestätigen", "Confirmer", "Confirmar", "Подтвердить"),
    ("About piGui", "关于 piGui", "piGui について", "piGui 정보", "Über piGui", "À propos de piGui",
     "Acerca de piGui", "О piGui"),
    ("Edit", "编辑", "編集", "편집", "Bearbeiten", "Modifier", "Editar", "Правка"),
    ("Input", "输入", "入力", "입력", "Eingabe", "Saisie", "Entrada", "Ввод"),
    ("Close", "关闭", "閉じる", "닫기", "Schließen", "Fermer", "Cerrar", "Закрыть"),
    ("Choose", "选择", "選択", "선택", "Auswahl", "Choisir", "Elegir", "Выбор"),
    ("OK", "确定", "決定", "확인", "OK", "OK", "OK", "OK"),
    ("Cancel", "取消", "キャンセル", "취소", "Abbrechen", "Annuler", "Cancelar", "Отмена"),
    ("Choose a folder", "选择文件夹", "フォルダを選択", "폴더 선택", "Ordner wählen",
     "Choisir un dossier", "Elegir carpeta", "Выбор папки"),
    ("Interface language", "界面语言", "表示言語", "인터페이스 언어", "Oberflächensprache",
     "Langue de l'interface", "Idioma de la interfaz", "Язык интерфейса"),
    ("Interface language (%s)", "界面语言（%s）", "表示言語（%s）", "인터페이스 언어 (%s)",
     "Oberflächensprache (%s)", "Langue de l'interface (%s)", "Idioma de la interfaz (%s)",
     "Язык интерфейса (%s)"),
    ("Interface language switched to %s", "界面语言已切到 %s", "表示言語を %s に切り替えました",
     "인터페이스 언어를 %s (으)로 변경했습니다", "Oberflächensprache: %s",
     "Langue de l'interface : %s", "Idioma de la interfaz: %s", "Язык интерфейса: %s"),
    ("Language file missing: %s", "找不到语言文件：%s", "言語ファイルが見つかりません: %s",
     "언어 파일을 찾을 수 없습니다: %s", "Sprachdatei fehlt: %s", "Fichier de langue manquant : %s",
     "Falta el archivo de idioma: %s", "Нет файла языка: %s"),
    ("Just now", "刚刚", "たった今", "방금", "gerade eben", "à l'instant", "ahora mismo",
     "только что"),
    ("%lld min ago", "%lld 分钟前", "%lld 分前", "%lld분 전", "vor %lld Min.", "il y a %lld min",
     "hace %lld min", "%lld мин назад"),
    ("%lld h ago", "%lld 小时前", "%lld 時間前", "%lld시간 전", "vor %lld Std.", "il y a %lld h",
     "hace %lld h", "%lld ч назад"),
    ("%lld day ago", "%lld 天前", "%lld 日前", "%lld일 전", "vor %lld Tag", "il y a %lld jour",
     "hace %lld día", "%lld дн. назад"),
    ("%lld days ago", "%lld 天前", "%lld 日前", "%lld일 전", "vor %lld Tagen",
     "il y a %lld jours", "hace %lld días", "%lld дн. назад"),
    ("pi not found. Install Pi (https://pi.dev), or set PIGUI_PI_CMD to the command to start.",
     "找不到 pi。请安装 Pi（https://pi.dev），或设置 PIGUI_PI_CMD 指向启动命令。",
     "pi が見つかりません。Pi（https://pi.dev）をインストールするか、PIGUI_PI_CMD を起動コマンドに設定してください。",
     "pi 를 찾을 수 없습니다. Pi(https://pi.dev)를 설치하거나 PIGUI_PI_CMD 를 시작 명령으로 설정하세요.",
     "pi nicht gefunden. Installieren Sie Pi (https://pi.dev) oder setzen Sie PIGUI_PI_CMD auf den Startbefehl.",
     "pi introuvable. Installez Pi (https://pi.dev) ou définissez PIGUI_PI_CMD sur la commande de lancement.",
     "No se encuentra pi. Instale Pi (https://pi.dev) o defina PIGUI_PI_CMD con el comando de inicio.",
     "pi не найден. Установите Pi (https://pi.dev) или укажите команду запуска в PIGUI_PI_CMD."),
    ("Failed to create the pipe.", "创建管道失败。", "パイプの作成に失敗しました。", "파이프 생성 실패.",
     "Erstellen der Pipe fehlgeschlagen.", "Échec de la création du pipe.",
     "No se pudo crear la tubería.", "Не удалось создать канал."),
    ("Failed to start pi (%lu):\n%s", "启动 pi 失败（%lu）：\n%s", "pi の起動に失敗しました（%lu）:\n%s",
     "pi 시작 실패 (%lu):\n%s", "Start von pi fehlgeschlagen (%lu):\n%s",
     "Échec du démarrage de pi (%lu) :\n%s", "Error al iniciar pi (%lu):\n%s",
     "Не удалось запустить pi (%lu):\n%s"),
    ("Starting processes is not implemented on this platform yet (Windows first).",
     "当前版本尚未在此平台实现进程启动（Windows 优先）。",
     "このプラットフォームでのプロセス起動はまだ未実装です（まず Windows）。",
     "이 플랫폼에서의 프로세스 시작은 아직 구현되지 않았습니다 (Windows 우선).",
     "Prozessstart ist auf dieser Plattform noch nicht implementiert (zuerst Windows).",
     "Le lancement de processus n'est pas encore implémenté sur cette plateforme (Windows d'abord).",
     "Iniciar procesos aún no está implementado en esta plataforma (primero Windows).",
     "Запуск процессов на этой платформе ещё не реализован (сначала Windows)."),

    # ---------- 关于框 ----------
    ("piGui %s · a GUI for the pi agent", "piGui %s · pi 代理的图形界面",
     "piGui %s · pi エージェントの GUI", "piGui %s · pi 에이전트 GUI", "piGui %s · GUI für den pi-Agenten",
     "piGui %s · interface pour l'agent pi", "piGui %s · interfaz del agente pi",
     "piGui %s · интерфейс для агента pi"),
    ("Sessions folder", "会话目录", "セッションフォルダ", "세션 폴더", "Sitzungsordner",
     "Dossier des sessions", "Carpeta de sesiones", "Папка сессий"),
    ("Current project", "当前项目", "現在のプロジェクト", "현재 프로젝트", "Aktuelles Projekt",
     "Projet actuel", "Proyecto actual", "Текущий проект"),
    ("How pi starts", "pi 启动方式", "pi の起動コマンド", "pi 시작 방법", "pi-Startbefehl",
     "Commande de lancement de pi", "Comando de inicio de pi", "Команда запуска pi"),
    ("Log file (send this if it will not open)", "日志（打不开/闪退时发这份文件）",
     "ログファイル（起動しない・落ちたときはこれを送ってください）", "로그 파일 (열리지 않으면 이 파일을 보내세요)",
     "Protokolldatei (bei Problemen bitte schicken)", "Fichier de journal (à envoyer en cas de problème)",
     "Archivo de registro (envíelo si no arranca)", "Файл журнала (пришлите его, если не открывается)"),
    ("Language: %s (the 🌐 button on the left changes it)",
     "界面语言：%s（点左边的 🌐 可以换）", "表示言語：%s（左の 🌐 で変更）",
     "언어: %s (왼쪽 🌐 로 변경)", "Sprache: %s (über die 🌐-Schaltfläche links)",
     "Langue : %s (bouton 🌐 à gauche)", "Idioma: %s (botón 🌐 a la izquierda)",
     "Язык: %s (кнопка 🌐 слева)"),
    ("Shortcuts:", "快捷键：", "ショートカット:", "단축키:", "Tastenkürzel:", "Raccourcis :",
     "Atajos:", "Сочетания клавиш:"),
    ("  Enter sends (queued while a turn is running)",
     "  Enter 发送（正在跑就自动排队，不抢当前那轮）", "  Enter 送信（実行中は自動でキュー入り）",
     "  Enter 전송 (실행 중이면 자동 대기)", "  Enter sendet (wird eingereiht, wenn ein Durchgang läuft)",
     "  Enter envoie (mis en file pendant un tour)", "  Enter envía (se encola durante un turno)",
     "  Enter — отправить (в очередь, если ход идёт)"),
    ("  Shift+Enter newline  ·  Esc stops", "  Shift+Enter 换行  ·  Esc 停止",
     "  Shift+Enter 改行  ·  Esc 停止", "  Shift+Enter 줄바꿈  ·  Esc 중지",
     "  Shift+Enter neue Zeile  ·  Esc stoppt", "  Shift+Enter saut de ligne  ·  Esc arrête",
     "  Shift+Enter salto  ·  Esc detiene", "  Shift+Enter — перенос  ·  Esc — стоп"),
    ("  Ctrl+V pastes attachments (files / screenshots)",
     "  Ctrl+V 粘贴附件（复制的文件 / 截图）", "  Ctrl+V で添付を貼り付け（ファイル / スクリーンショット）",
     "  Ctrl+V 첨부 붙여넣기 (파일 / 화면 캡처)", "  Ctrl+V fügt Anhänge ein (Dateien / Screenshots)",
     "  Ctrl+V colle des pièces jointes (fichiers / captures)", "  Ctrl+V pega adjuntos (archivos / capturas)",
     "  Ctrl+V — вставить вложения (файлы / снимки экрана)"),
    ("  Ctrl+= / Ctrl+- / Ctrl+0 zoom the text", "  Ctrl+= / Ctrl+- / Ctrl+0 缩放字号",
     "  Ctrl+= / Ctrl+- / Ctrl+0 文字サイズ変更", "  Ctrl+= / Ctrl+- / Ctrl+0 글자 크기",
     "  Ctrl+= / Ctrl+- / Ctrl+0 skalieren", "  Ctrl+= / Ctrl+- / Ctrl+0 zoom du texte",
     "  Ctrl+= / Ctrl+- / Ctrl+0 escala del texto", "  Ctrl+= / Ctrl+- / Ctrl+0 — масштаб текста"),
    ("  The folder button (top of the left column) or Ctrl+O picks a project folder",
     "  左侧最上面的文件夹按钮，或 Ctrl+O：选一个项目文件夹",
     "  左カラム一番上のフォルダーボタン、または Ctrl+O でプロジェクトフォルダーを選択",
     "  왼쪽 열 맨 위 폴더 버튼 또는 Ctrl+O로 프로젝트 폴더를 선택",
     "  Schaltfläche „Ordner“ (links oben) oder Strg+O wählt einen Projektordner",
     "  Le bouton Dossier (en haut de la colonne de gauche) ou Ctrl+O choisit un dossier de projet",
     "  El botón Carpeta (arriba a la izquierda) o Ctrl+O elige una carpeta de proyecto",
     "  Кнопка «Папка» (слева вверху) или Ctrl+O выбирает папку проекта"),
    ("  Ctrl+N starts a new chat in the current project", "  Ctrl+N 在当前项目里新建会话",
     "  Ctrl+N で現在のプロジェクトに新セッション", "  Ctrl+N 현재 프로젝트에 새 세션",
     "  Strg+N startet eine neue Sitzung im aktuellen Projekt", "  Ctrl+N nouvelle session dans le projet actuel",
     "  Ctrl+N inicia una sesión en el proyecto actual", "  Ctrl+N — новая сессия в текущем проекте"),
("  Left column, top to bottom: folder, rescan sessions, language, about",
     "  左边一列从上到下：选文件夹、重扫会话、界面语言、关于",
     "  左カラムは上から：フォルダー、セッション再スキャン、言語、情報",
     "  왼쪽 열은 위에서 아래로: 폴더, 세션 다시 검색, 언어, 정보",
     "  Linke Spalte von oben nach unten: Ordner, Sitzungen neu einlesen, Sprache, Info",
     "  Colonne de gauche, de haut en bas : dossier, rescanner les sessions, langue, à propos",
     "  Columna izquierda, de arriba abajo: carpeta, reescanear sesiones, idioma, información",
     "  Левая колонка сверху вниз: папка, пересканировать сессии, язык, справка"),
    ("  Sidebar: + on a project row = new chat in that folder; click a project name to collapse",
     "  侧栏：项目行右边的 + = 在这个文件夹下新建会话；点项目名 = 折叠/展开",
     "  サイドバー：プロジェクト行の + = そのフォルダで新セッション；名前をクリックで畳む",
     "  사이드바: 프로젝트 행의 + = 그 폴더에서 새 세션; 이름을 클릭하면 접기",
     "  Seitenleiste: + an einer Projektzeile = neue Sitzung in diesem Ordner; Name klicken zum Einklappen",
     "  Barre latérale : + sur une ligne projet = nouvelle session dans ce dossier ; cliquer le nom pour replier",
     "  Barra lateral: + en una fila de proyecto = nueva sesión en esa carpeta; clic en el nombre para plegar",
     "  Панель: + в строке проекта = новая сессия в этой папке; клик по имени — свернуть"),
    ("Rendering", "渲染", "レンダリング", "렌더링", "Rendering", "Rendu", "Renderizado", "Рендеринг"),
    ("Rendering: software backend (awtk_be_soft.dll, CPU raster). Used when there is no GPU driver, on remote desktop or in a VM; the UI is the same (color emoji included). To force GPU: set AWTK_BACKEND=gl3.",
     "渲染：软件后端（awtk_be_soft.dll，CPU 光栅化）。没显卡驱动 / 远程桌面 / 虚拟机就走这条路，界面一样（彩色 emoji 也画）。想换回 GPU：设环境变量 AWTK_BACKEND=gl3。",
     "レンダリング：ソフトウェアバックエンド（awtk_be_soft.dll、CPU ラスタライズ）。GPU ドライバがない環境・リモートデスクトップ・仮想マシンではこちらになり、UI は同じです（カラー emoji も描画）。GPU 固定は AWTK_BACKEND=gl3。",
     "렌더링: 소프트웨어 백엔드(awtk_be_soft.dll, CPU 래스터). GPU 드라이버가 없거나 원격 데스크톱/가상 머신이면 이 경로를 사용하며 UI 는 동일합니다(컬러 이모지도 그림). GPU 강제: AWTK_BACKEND=gl3.",
     "Rendering: Software-Backend (awtk_be_soft.dll, CPU-Raster). Kommt ohne GPU-Treiber, per Remote-Desktop oder in VMs zum Einsatz; die Oberfläche ist identisch (farbige Emoji inklusive). GPU erzwingen: AWTK_BACKEND=gl3.",
     "Rendu : backend logiciel (awtk_be_soft.dll, rastérisation CPU). Utilisé sans pilote GPU, en bureau à distance ou en machine virtuelle ; l'interface est identique (emoji couleur compris). Pour forcer le GPU : AWTK_BACKEND=gl3.",
     "Renderizado: backend de software (awtk_be_soft.dll, rasterizado por CPU). Se usa sin controlador GPU, en escritorio remoto o máquinas virtuales; la interfaz es igual (emoji a color incluidos). Para forzar GPU: AWTK_BACKEND=gl3.",
     "Рендеринг: программный бэкенд (awtk_be_soft.dll, растеризация CPU). Используется без драйвера GPU, в удалённом столе или виртуалке; интерфейс тот же (цветные эмодзи тоже). Принудительный GPU: AWTK_BACKEND=gl3."),
    ("Rendering: GPU backend (awtk_be_gl3.dll, OpenGL). Falls back to awtk_be_soft.dll (CPU) when OpenGL is not good enough. To force software: set PIGUI_SOFT=1.",
     "渲染：GPU 后端（awtk_be_gl3.dll，OpenGL）。OpenGL 不够时自动换 awtk_be_soft.dll（CPU 画）。想强制走软件渲染：设环境变量 PIGUI_SOFT=1。",
     "レンダリング：GPU バックエンド（awtk_be_gl3.dll、OpenGL）。OpenGL が条件に合わない場合は awtk_be_soft.dll（CPU）に自動で切り替わります。ソフト強制は PIGUI_SOFT=1。",
     "렌더링: GPU 백엔드(awtk_be_gl3.dll, OpenGL). OpenGL 이 충분하지 않으면 자동으로 awtk_be_soft.dll(CPU) 로 전환합니다. 소프트웨어 강제: PIGUI_SOFT=1.",
     "Rendering: GPU-Backend (awtk_be_gl3.dll, OpenGL). Wenn OpenGL nicht ausreicht, wird automatisch auf awtk_be_soft.dll (CPU) gewechselt. Software erzwingen: PIGUI_SOFT=1.",
     "Rendu : backend GPU (awtk_be_gl3.dll, OpenGL). Bascule automatiquement sur awtk_be_soft.dll (CPU) si OpenGL ne suffit pas. Pour forcer le logiciel : PIGUI_SOFT=1.",
     "Renderizado: backend GPU (awtk_be_gl3.dll, OpenGL). Cambia automáticamente a awtk_be_soft.dll (CPU) si OpenGL no basta. Para forzar software: PIGUI_SOFT=1.",
     "Рендеринг: GPU-бэкенд (awtk_be_gl3.dll, OpenGL). При недостаточном OpenGL автоматически переключается на awtk_be_soft.dll (CPU). Принудительный софт: PIGUI_SOFT=1."),
    ("Fonts are read from the system font folders at runtime (no fonts are shipped); fallback per code point.",
     "字体：运行时从系统字体目录读取（不打包任何字体）；逐码点回退。",
     "フォント：実行時にシステムフォントフォルダから読みます（フォント同梱なし）。コードポイントごとにフォールバック。",
     "글꼴: 실행 시 시스템 글꼴 폴더에서 읽습니다(글꼴 번들 없음). 코드포인트별로 대체.",
     "Schriften werden zur Laufzeit aus den Schriftordnern des Systems gelesen (keine Schriften mitgeliefert); Rückfall pro Codepunkt.",
     "Polices lues dans les dossiers de polices du système à l'exécution (aucune police livrée) ; repli par point de code.",
     "Las fuentes se leen de las carpetas del sistema en tiempo de ejecución (sin fuentes incluidas); alternativa por punto de código.",
     "Шрифты читаются из системных папок во время работы (шрифты не поставляются); подстановка по кодовой точке."),
    ("UI font", "正文", "本文", "본문", "Textschrift", "Police du texte", "Fuente de texto", "Основной шрифт"),
    ("Mono font", "等宽", "等幅", "고정폭", "Breitenschrift", "Police à chasse fixe", "Fuente monoespaciada",
     "Моноширинный шрифт"),
    ("Bold font", "粗体", "太字", "굵게", "Fettschrift", "Police en gras", "Fuente negrita", "Полужирный"),
    ("Symbols font", "符号", "記号", "기호", "Symbolschrift", "Police de symboles", "Fuente de símbolos",
     "Символьный шрифт"),
    ("Mono emoji font", "黑白 emoji", "白黒 emoji", "흑백 이모지", "Mono-Emoji-Schrift",
     "Police emoji monochrome", "Fuente emoji monocroma", "Ч/б эмодзи"),
    ("Color emoji font", "彩色 emoji", "カラー emoji", "컬러 이모지", "Farb-Emoji-Schrift",
     "Police emoji couleur", "Fuente emoji a color", "Цветные эмодзи"),
    ("(built-in default)", "（内置默认）", "（内蔵デフォルト）", "(기본 내장)", "(Standard integriert)",
     "(par défaut intégré)", "(predeterminada integrada)", "(встроенный)"),
    ("(no Bold face on this system; titles are not bolded)",
     "（系统没有 Bold face，标题不加粗）", "（このシステムに Bold face がなく、太字になりません）",
     "(이 시스템에 Bold face 가 없어 굵게 표시되지 않음)",
     "(keine Bold-Variante auf diesem System; Titel nicht fett)",
     "(pas de variante grasse sur ce système ; titres non gras)",
     "(no hay variante negrita en este sistema; títulos sin negrita)",
     "(в системе нет Bold-начертания; заголовки не жирные)"),
    ("(none)", "（无）", "（なし）", "(없음)", "(keine)", "(aucune)", "(ninguna)", "(нет)"),
    ("Keep scrolling with the mouse wheel to see the rest.",
     "下面看不完可以用鼠标滚轮继续滚。", "最後まで見えない場合はマウスホイールでスクロールしてください。",
     "다 보이지 않으면 마우스 휠로 스크롤하세요.", "Mit dem Mausrad weiter scrollen, um den Rest zu sehen.",
     "Faites défiler à la molette pour voir la suite.", "Desplácese con la rueda para ver el resto.",
     "Прокручивайте колесом, чтобы увидеть остальное."),
    ("Color emoji: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
     "彩色 emoji 图形：Twemoji © X Inc.，CC-BY 4.0（github.com/mozilla/twemoji-colr）",
     "カラー emoji: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
     "컬러 이모지: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
     "Farb-Emoji: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
     "Emoji couleur : Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
     "Emoji a color: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
     "Цветные эмодзи: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)"),
    ("Built-in fallback fonts: AWTK default.ttf / default_full.ttf",
     "内置回退字体：AWTK default.ttf / default_full.ttf", "内蔵フォールバックフォント: AWTK default.ttf / default_full.ttf",
     "기본 대체 글꼴: AWTK default.ttf / default_full.ttf",
     "Integrierte Ausweichschriften: AWTK default.ttf / default_full.ttf",
     "Polices de repli intégrées : AWTK default.ttf / default_full.ttf",
     "Fuentes alternativas integradas: AWTK default.ttf / default_full.ttf",
     "Встроенные запасные шрифты: AWTK default.ttf / default_full.ttf"),
]


def esc(v):
    return v.replace("\\", "\\\\").replace("\n", "\\n")


def esckey(k):
    # key 里带 = 会被当成分隔符（例：“Ctrl+= …”、“…PIGUI_SOFT=1.”），生成时写成 \=
    return esc(k).replace("=", "\\=")


def gen():
    d = os.path.join(ROOT, "res", "i18n")
    os.makedirs(d, exist_ok=True)
    for i, code in enumerate(LANGS):
        lines = ["# piGui 翻译表：左边是代码里的英文 key，右边是 %s 文案。" % code,
                 "# 这一份由 tools/gen_i18n.py 生成（要改文案就改那个文件），一行一条，\\n = 换行。",
                 "# 缺 key 就显示英文原文，不会出空白。key 里的 = 写成 \\=；key 开头的空格是文案的一部分，别删。"]
        for k in KEYS:
            key = k[0]
            val = k[i + 1]
            if val == "":
                continue
            lines.append("%s=%s" % (esckey(key), esc(val)))
        p = os.path.join(d, code + ".txt")
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(lines) + "\n")
        print("wrote %s (%d 条)" % (p, len(KEYS)))


def dupes():
    seen = {}
    bad = []
    for k in KEYS:
        key = k[0]
        if key in seen:
            bad.append(key)
        seen[key] = True
    for k in KEYS:
        specs = re.findall(r"%[-+ #0-9.*]*[a-zA-Z]", k[0])
        for i, lang in enumerate(LANGS):
            got = re.findall(r"%[-+ #0-9.*]*[a-zA-Z]", k[i + 1])
            if got != specs:
                print("!! 格式符不一致 %s: key=%s %s=%s" % (lang, k[0], lang, k[i + 1]))
                bad.append(k[0])
    if bad:
        print("有问题：%s" % set(bad))
        return False
    return True


def apply():
    """一次性迁移：把代码里的中文原文换成英文 key（T("...")）。"""
    order = sorted(KEYS, key=lambda k: -len(k[1]))
    for path in SRC:
        if not os.path.exists(path):
            continue
        with open(path, encoding="utf-8") as f:
            text = f.read()
        n = 0
        for k in order:
            key, zh = k[0], k[1]
            pat = '"%s"' % zh
            if pat in text:
                c = text.count(pat)
                text = text.replace(pat, 'T("%s")' % key)
                n += c
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        print("%s: 换了 %d 处" % (os.path.basename(path), n))


def cstr(s):
    return s.replace(r'\n', '\n').replace(r'\t', '\t').replace(r'\"', '"').replace(r'\\', '\\')


def tr_calls(src):
    """把 TR(...) 里的字符串字面量当 key。
    除了 TR("...")，也算 TR(cond ? "a" : "b") 这种（时间单复数就这么写）。"""
    out = []
    lit = re.compile(r'"((?:[^"\\]|\\.)*)"')
    i = 0
    while True:
        j = src.find("TR(", i)
        if j < 0:
            break
        k = j + 3
        depth = 1
        while k < len(src) and depth > 0:
            c = src[k]
            if c == '"':
                k += 1
                while k < len(src) and src[k] != '"':
                    if src[k] == "\\":
                        k += 1
                    k += 1
            elif c == "(":
                depth += 1
            elif c == ")":
                depth -= 1
            k += 1
        for m in lit.finditer(src[j + 3 : k - 1]):
            out.append(cstr(m.group(1)))
        i = k
    return out


def used_keys():
    """代码里的 TR("...") + XML 里的 text/tips/title 属性值。"""
    used = set()
    for path in SRC:
        if not os.path.exists(path):
            continue
        for k in tr_calls(io.open(path, encoding="utf-8").read()):
            used.add(k)
    attr = re.compile(r'\b(text|tips|title)="([^"]*)"')
    d = os.path.join(ROOT, "res", "assets", "default", "raw", "ui")
    if os.path.isdir(d):
        for fn in os.listdir(d):
            if not fn.endswith(".xml"):
                continue
            for m in attr.finditer(io.open(os.path.join(d, fn), encoding="utf-8").read()):
                v = m.group(2).strip()
                # 没字母的就不是文案（图标 / + / ▾ 这种），不查
                if v != "" and v != "piGui" and any(c in ascii_letters for c in v):
                    used.add(v)
    return used


def c_parse_table(path):
    """用 C 那边（src/i18n.c）同样的规则读一份表，验证 key 能完整对上。"""
    out = {}
    for ln in io.open(path, encoding="utf-8"):
        ln = ln.rstrip("\n")
        if ln.startswith("#"):
            continue
        i = 0
        while i < len(ln):
            if ln[i] == "\\" and i + 1 < len(ln):
                i += 2
                continue
            if ln[i] == "=":
                break
            i += 1
        if i == 0 or i >= len(ln):
            continue
        key = ln[:i].replace("\\=", "=").replace("\\n", "\n").replace("\\t", "\t").replace("\\\\", "\\")
        out[key] = ln[i + 1:]
    return out


def check():
    """代码/XML 里用到的 key 都在表里吗（不在就会漏英文）；生成的表能读回吗。"""
    have = set(k[0] for k in KEYS)
    used = used_keys()
    missing = sorted(used - have)
    for k in missing:
        print("缺 key: %r" % (k,))
    for k in sorted(have - used):
        print("表里有但界面里没用到: %r" % k)
    for code in LANGS:
        p = os.path.join(ROOT, "res", "i18n", code + ".txt")
        if not os.path.exists(p):
            print("没生成 %s" % p)
            missing.append(p)
            continue
        rt = set(c_parse_table(p).keys())
        for k in sorted(have - rt):
            # 生成/读取一轮后对不上：key 里带 = 或者开头有空格，格式被弄坏了
            print("读不回来: %s 里没 %r" % (code, k))
            missing.append(k)
    return len(missing) == 0


if __name__ == "__main__":
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass
    if not dupes():
        sys.exit(1)
    if "--apply" in sys.argv:
        apply()
    elif "--check" in sys.argv:
        sys.exit(0 if check() else 1)
    else:
        gen()
    print("key 总数：%d" % len(KEYS))
