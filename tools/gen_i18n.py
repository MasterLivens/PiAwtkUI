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

格式：KEYS 里每条 = (英文key, zh, ja, ko, de, fr, es, ru, vi)。
译文里的换行写 \n（生成时保持一行一条）。
"""
import io
import os
import re
import sys
from string import ascii_letters

LANGS = ["zh", "ja", "ko", "de", "fr", "es", "ru", "vi"]
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = [os.path.join(ROOT, "src", f) for f in
       ["app.c", "chat.c", "pi.c", "util.c", "sessions.c", "clip.c"]]

# (key, zh, ja, ko, de, fr, es, ru)
KEYS = [
    ("Stop", "停止", "停止", "중지", "Stopp", "Arrêter", "Detener", "Стоп", "Dừng"),
    ("Send", "发送", "送信", "전송", "Senden", "Envoyer", "Enviar", "Отправить", "Gửi"),
    ("Attach", "附件", "添付", "첨부", "Anhang", "Joindre", "Adjuntar", "Файл", "Đính kèm"),
    ("Clear", "清除", "クリア", "지우기", "Löschen", "Effacer", "Borrar", "Очистить", "Xoá"),
    ("Model", "模型", "モデル", "모델", "Modell", "Modèle", "Modelo", "Модель", "Mô hình"),
    ("Thinking", "思考", "推論", "사고", "Denken", "Raisonnement", "Razonar", "Размышление", "Suy nghĩ"),
    ("Thinking level", "思考等级", "推論レベル", "사고 수준", "Denkstufe", "Niveau de raisonnement",
                         "Nivel de razonamiento", "Уровень размышления", "Mức suy nghĩ"),
    ("Model (%d)", "模型（%d）", "モデル（%d）", "모델 (%d)", "Modell (%d)", "Modèle (%d)", "Modelo (%d)",
                         "Модель (%d)", "Mô hình (%d)"),
    ("Sessions", "会话", "セッション", "세션", "Sitzungen", "Sessions", "Sesiones", "Сессии", "Phiên"),
    ("Sessions (%d selected)", "会话（已选 %d 项）", "セッション（%d 件選択）", "세션 (%d개 선택됨)",
                                  "Sitzungen (%d ausgewählt)", "Sessions (%d sélectionnées)",
                                  "Sesiones (%d seleccionadas)", "Сессии (выбрано %d)",
                                  "Phiên (%d đã chọn)"),
    ("Filter sessions…", "过滤会话…", "セッションを絞り込み…", "세션 필터…", "Sitzungen filtern…",
                         "Filtrer les sessions…", "Filtrar sesiones…", "Фильтр сессий…", "Lọc phiên…"),
    ("Filter…", "过滤…", "絞り込み…", "필터…", "Filtern…", "Filtre…", "Filtrar…", "Фильтр…", "Lọc…"),
    ("No session open", "未打开会话", "セッションを開いていません", "세션 없음", "Keine Sitzung geöffnet",
                         "Aucune session ouverte", "Ninguna sesión abierta", "Сессия не открыта", "Chưa mở phiên nào"),
    ("(untitled session)", "(无标题会话)", "(無題)", "(제목 없음)", "(ohne Titel)", "(sans titre)",
                         "(sin título)", "(без названия)", "(phiên không tên)"),
    ("(no sessions)", "（无会话）", "（セッションなし）", "(세션 없음)", "(keine Sitzungen)", "(aucune session)",
                         "(sin sesiones)", "(нет сессий)", "(không có phiên)"),
    ("(added)", "（手动添加）", "（手动加入）", "(수동 추가)", "(hinzugefügt)", "(ajoutée)", "(añadido)",
                         "(добавлено)", "(thêm vào)"),
    ("running", "运行中", "実行中", "실행 중", "läuft", "en cours", "en ejecución", "выполняется",
                         "đang chạy"),
    ("idle", "空闲", "待機", "대기", "bereit", "inactif", "inactivo", "ожидание", "chờ"),
    ("%d projects · %d sessions%s", "%d 个项目 · %d 个会话%s", "プロジェクト %d 件 · セッション %d 件%s",
                         "프로젝트 %d개 · 세션 %d개%s", "%d Projekte · %d Sitzungen%s", "%d projets · %d sessions%s",
                         "%d proyectos · %d sesiones%s", "Проектов: %d · Сессий: %d%s", "%d dự án · %d phiên%s"),
    ("Back to bottom", "回到底部", "最下部へ", "맨 아래로", "Zum Ende", "Aller en bas", "Ir abajo", "Вниз",
                         "Xuống cuối"),
    ("Delete", "删除", "削除", "삭제", "Löschen", "Supprimer", "Eliminar", "Удалить", "Xoá"),
    ("Done", "完成", "完了", "완료", "Fertig", "Terminé", "Listo", "Готово", "Xong"),
    ("Project", "项目", "プロジェクト", "프로젝트", "Projekt", "Projet", "Proyecto", "Проект", "Dự án"),
    ("%d selected", "已选 %d 个", "%d 件選択", "%d개 선택됨", "%d ausgewählt", "%d sélectionnées",
                         "%d seleccionadas", "Выбрано: %d", "đã chọn %d"),
    ("Delete %d sessions?", "删 %d 个会话？", "%d 件のセッションを削除しますか？", "%d개의 세션을 삭제할까요?",
                         "%d Sitzungen löschen?", "Supprimer %d sessions ?", "¿Eliminar %d sesiones?",
                         "Удалить %d сессий?", "Xoá %d phiên?"),
    ("\n…and %d more", "\n…还有 %d 个", "\n…ほか %d 件", "\n…외 %d개", "\n…und %d weitere",
                         "\n…et %d de plus", "\n…y %d más", "\n…и ещё %d", "\n…và %d mục nữa"),
    ("Could not delete the session file (is pi still writing it?)", "会话文件没删掉（pi 还在写它？）",
                         "セッションファイルを削除できませんでした（pi が書き込み中？）", "세션 파일을 삭제하지 못함 (pi 가 아직 쓰는 중?)",
                         "Die Sitzungsdatei konnte nicht gelöscht werden (schreibt pi sie noch?)",
                         "Impossible de supprimer le fichier de session (pi est en train d'écrire ?)",
                         "No se pudo eliminar el archivo de sesión (¿pi lo está escribiendo?)",
                         "Не удалось удалить файл сессии (возможно, pi ещё пишет его?)",
                         "Không xoá được tệp phiên (pi có đang ghi tệp này không?)"),
    ("Select sessions to delete…", "选会话来删…", "削除するセッションを選ぶ…", "삭제할 세션 선택…",
                         "Sitzungen zum Löschen auswählen…", "Sélectionner les sessions à supprimer…",
                         "Seleccionar sesiones para eliminar…", "Выбрать сессии для удаления…", "Chọn phiên để xoá…"),
    ("Delete selected (%d)", "删选中的（%d）", "選択済み (%d) を削除", "선택한 %d개 삭제", "Ausgewählte löschen (%d)",
                         "Supprimer la sélection (%d)", "Eliminar seleccionadas (%d)", "Удалить выбранные (%d)",
                         "Xoá đã chọn (%d)"),
    ("Finish selecting", "选完了", "選択を終了", "선택 종료", "Auswahl beenden", "Terminer la sélection",
                         "Terminar selección", "Закончить выбор", "Chọn xong"),
    ("Delete all sessions in this project (%d)", "删这个项目里所有会话（%d）", "このプロジェクトの全セッションを削除 (%d)",
                         "이 프로젝트의 모든 세션 삭제 (%d)", "Alle Sitzungen dieses Projekts löschen (%d)",
                         "Supprimer toutes les sessions du projet (%d)", "Eliminar todas las sesiones del proyecto (%d)",
                         "Удалить все сессии проекта (%d)", "Xoá mọi phiên trong dự án này (%d)"),
    ("Select this project's sessions", "选这个项目里的会话", "このプロジェクトのセッションを選択", "이 프로젝트 세션 선택",
                         "Sitzungen dieses Projekts auswählen", "Sélectionner les sessions du projet",
                         "Seleccionar sesiones del proyecto", "Выбрать сессии проекта", "Chọn các phiên của dự án này"),
    ("Add this project's sessions to the selection", "把这个项目里的会话加进选中", "このプロジェクトのセッションを選択に追加",
                         "이 프로젝트 세션을 선택에 추가", "Sitzungen dieses Projekts zur Auswahl hinzufügen",
                         "Ajouter les sessions du projet à la sélection", "Añadir sesiones del proyecto a la selección",
                         "Добавить сессии проекта к выбранному", "Thêm các phiên của dự án này vào lựa chọn"),
    ("· not connected", "· 未连接", "· 未接続", "· 미연결", "· nicht verbunden", "· non connecté",
                         "· no conectado", "· нет соединения", "· chưa kết nối"),
    ("· ready", "· 就绪", "· 準備完了", "· 준비", "· bereit", "· prêt", "· listo", "· готово", "· sẵn sàng"),
    ("· working", "· 工作中", "· 作業中", "· 작업 중", "· arbeitet", "· en cours", "· trabajando",
                         "· работает", "· đang làm"),
    ("· stopped", "· 已停止", "· 停止済み", "· 중지됨", "· gestoppt", "· arrêté", "· detenido",
                         "· остановлено", "· đã dừng"),
    ("· disconnected", "· 已断开", "· 切断済み", "· 연결 끊김", "· getrennt", "· déconnecté", "· desconectado",
                         "· отключено", "· mất kết nối"),
    ("· starting", "· 启动中", "· 起動中", "· 시작 중", "· startet", "· démarrage", "· iniciando", "· запуск",
                         "· đang khởi động"),
    ("· start failed", "· 启动失败", "· 起動失敗", "· 시작 실패", "· Start fehlgeschlagen",
                         "· échec du démarrage", "· fallo al iniciar", "· сбой запуска", "· khởi động thất bại"),
    ("· opening session…", "· 打开会话…", "· セッションを開いています…", "· 세션 여는 중…", "· Sitzung wird geöffnet…",
                         "· ouverture de la session…", "· abriendo sesión…", "· открываю сессию…", "· đang mở phiên…"),
    ("· stopping…", "· 停止中…", "· 停止中…", "· 중지 중…", "· wird gestoppt…", "· arrêt en cours…",
                         "· deteniendo…", "· останавливаю…", "· đang dừng…"),
    ("running…", "运行中…", "実行中…", "실행 중…", "läuft…", "en cours…", "en ejecución…", "выполняется…",
                         "đang chạy…"),
    ("running · %d queued", "运行中 · 排队 %d", "実行中 · キュー %d 件", "실행 중 · 대기 %d개",
                         "läuft · %d in Warteschlange", "en cours · %d en file", "en ejecución · %d en cola",
                         "выполняется · %d в очереди", "đang chạy · %d đang xếp hàng"),
    ("%d commands", "%d 条命令", "コマンド %d 件", "명령 %d개", "%d Befehle", "%d commandes", "%d comandos",
                         "Команд: %d", "%d lệnh"),
    ("context %.0f%% (%.0fk/%.0fk)", "上下文 %.0f%% (%.0fk/%.0fk)", "コンテキスト %.0f%% (%.0fk/%.0fk)",
                         "컨텍스트 %.0f%% (%.0fk/%.0fk)", "Kontext %.0f%% (%.0fk/%.0fk)", "Contexte %.0f%% (%.0fk/%.0fk)",
                         "Contexto %.0f%% (%.0fk/%.0fk)", "Контекст %.0f%% (%.0fk/%.0fk)",
                         "ngữ cảnh %.0f%% (%.0fk/%.0fk)"),
    ("total %.0fk", "累计 %.0fk", "累計 %.0fk", "누적 %.0fk", "Gesamt %.0fk", "Total %.0fk", "Total %.0fk",
                         "Всего %.0fk", "tổng %.0fk"),
    ("Type a message  ·  Enter sends  ·  Shift+Enter newline",
                         "输入消息  ·  Enter 发送  ·  Shift+Enter 换行", "メッセージを入力  ·  Enter 送信  ·  Shift+Enter 改行",
                         "메시지 입력  ·  Enter 전송  ·  Shift+Enter 줄바꿈",
                         "Nachricht eingeben  ·  Enter sendet  ·  Shift+Enter neue Zeile",
                         "Saisir un message  ·  Enter envoie  ·  Shift+Enter saut de ligne",
                         "Escribir un mensaje  ·  Enter envía  ·  Shift+Enter salto de línea",
                         "Введите сообщение  ·  Enter отправить  ·  Shift+Enter перенос",
                         "Nhập tin nhắn  ·  Enter để gửi  ·  Shift+Enter xuống dòng"),
    ("[image]", "[图片]", "[画像]", "[이미지]", "[Bild]", "[image]", "[imagen]", "[рис.]", "[hình ảnh]"),
    ("Attachments %d:", "附件 %d：", "添付 %d 件:", "첨부 %d개:", "Anhänge %d:", "Pièces jointes %d :",
                         "Adjuntos %d:", "Вложения %d:", "Đính kèm %d:"),
    ("(only the paths go to pi; pi reads them itself)", "（只把路径交给 pi，pi 自己用工具读）",
                         "（パスだけを pi に渡します。pi がツールで読みます）", "(경로만 pi 에 전달, pi 가 도구로 읽습니다)",
                         "(nur die Pfade werden an pi übergeben; pi liest sie selbst)",
                         "(seuls les chemins sont transmis à pi ; pi les lit lui-même)",
                         "(solo se entregan rutas a pi; pi las lee con sus herramientas)",
                         "(передаются только пути; pi читает их сам)", "(chỉ đường dẫn được gửi cho pi; pi tự đọc tệp)"),
    ("Attachments (read these files with tools):", "附件（请用工具读这些文件）：", "添付（ツールでこれらのファイルを読んでください）:",
                         "첨부 (도구로 이 파일들을 읽어 주세요):", "Anhänge (diese Dateien bitte mit Tools lesen):",
                         "Pièces jointes (lisez ces fichiers avec les outils) :",
                         "Adjuntos (lea estos archivos con herramientas):",
                         "Вложения (прочитайте эти файлы инструментами):", "Đính kèm (pi dùng công cụ để đọc):"),
    ("(empty message)", "（空消息）", "（空のメッセージ）", "(빈 메시지)", "(leere Nachricht)", "(message vide)",
                         "(mensaje vacío)", "(пустое сообщение)", "(tin nhắn trống)"),
    ("At most 8 attachments", "附件最多 8 个", "添付は最大 8 件", "첨부는 최대 8개", "Höchstens 8 Anhänge",
                         "8 pièces jointes au maximum", "Máximo 8 adjuntos", "Не больше 8 вложений",
                         "Tối đa 8 tệp đính kèm"),
    ("pi is not running; cannot send", "pi 未运行，无法发送", "pi が起動していないため送信できません",
                         "pi 가 실행 중이 아니라 전송할 수 없습니다", "pi läuft nicht; Senden nicht möglich",
                         "pi n'est pas lancé ; envoi impossible", "pi no está en ejecución; no se puede enviar",
                         "pi не запущен; отправка невозможна", "pi không chạy; không gửi được"),
    ("Send failed", "发送失败", "送信に失敗しました", "전송 실패", "Senden fehlgeschlagen", "Échec de l'envoi",
                         "Error al enviar", "Отправка не удалась", "Gửi thất bại"),
    ("Queued: starts after the current turn", "已排队：当前这轮结束后自动开始", "キューに入りました：現在のターンの後に自動開始",
                         "대기열에 추가됨: 현재 턴이 끝나면 자동 시작", "Eingereiht: startet nach dem laufenden Durchgang",
                         "Placé en file : démarrera après le tour en cours", "En cola: comenzará tras el turno actual",
                         "В очереди: начнётся после текущего хода", "Đã xếp hàng: chạy sau lượt hiện tại"),
    ("Session switch cancelled by an extension", "会话切换被扩展取消", "拡張によりセッション切り替えが取り消されました",
                         "확장 프로그램이 세션 전환을 취소했습니다", "Sitzungswechsel von einer Extension abgebrochen",
                         "Changement de session annulé par une extension",
                         "Cambio de sesión cancelado por una extensión", "Переключение сессий отменено расширением",
                         "Việc chuyển phiên bị tiện ích mở rộng huỷ"),
    ("Compacting context…", "正在压缩上下文…", "コンテキストを圧縮中…", "컨텍스트 압축 중…", "Kontext wird verdichtet…",
                         "Compression du contexte…", "Compactando contexto…", "Сжимаю контекст…", "Đang nén ngữ cảnh…"),
    ("Compaction cancelled", "压缩已取消", "圧縮は取り消されました", "압축이 취소되었습니다", "Verdichtung abgebrochen",
                         "Compression annulée", "Compactación cancelada", "Сжатие отменено", "Đã huỷ nén"),
    ("Compacted context: %dk -> about %dk", "已压缩上下文：%dk -> 约 %dk", "コンテキストを圧縮しました：%dk -> 約 %dk",
                         "컨텍스트 압축: %dk -> 약 %dk", "Kontext verdichtet: %dk -> ca. %dk",
                         "Contexte compressé : %dk -> env. %dk", "Contexto compactado: %dk -> aprox. %dk",
                         "Контекст сжат: %dk -> около %dk", "Ngữ cảnh đã nén: %dk -> khoảng %dk"),
    ("unknown error", "未知错误", "不明なエラー", "알 수 없는 오류", "unbekannter Fehler", "erreur inconnue",
                         "error desconocido", "неизвестная ошибка", "lỗi không rõ"),
    ("Compaction failed: %s", "压缩失败：%s", "圧縮に失敗しました: %s", "압축 실패: %s",
                         "Verdichtung fehlgeschlagen: %s", "Échec de la compression : %s", "Error al compactar: %s",
                         "Сбой сжатия: %s", "Nén thất bại: %s"),
    ("Auto retry %d/%d: %s", "自动重试 %d/%d：%s", "自動リトライ %d/%d: %s", "자동 재시도 %d/%d: %s",
                         "Automatischer Versuch %d/%d: %s", "Nouvelle tentative %d/%d : %s",
                         "Reintento automático %d/%d: %s", "Автоповтор %d/%d: %s", "Tự thử lại %d/%d: %s"),
    ("Retry succeeded", "重试成功", "リトライ成功", "재시도 성공", "Wiederholung erfolgreich",
                         "Nouvelle tentative réussie", "Reintento correcto", "Повтор удался", "Thử lại thành công"),
    ("Retry failed", "重试失败", "リトライ失敗", "재시도 실패", "Wiederholung fehlgeschlagen",
                         "Échec de la nouvelle tentative", "Reintento fallido", "Повтор не удался", "Thử lại thất bại"),
    ("Extension error: %s", "扩展错误：%s", "拡張エラー: %s", "확장 오류: %s", "Extension-Fehler: %s",
                         "Erreur d'extension : %s", "Error de extensión: %s", "Ошибка расширения: %s",
                         "Lỗi tiện ích mở rộng: %s"),
    ("pi exited (code %d)", "pi 进程已退出（代码 %d）", "pi プロセスが終了しました（コード %d）", "pi 프로세스가 종료되었습니다 (코드 %d)",
                         "pi hat beendet (Code %d)", "pi a quitté (code %d)", "pi terminó (código %d)",
                         "pi завершился (код %d)", "pi đã thoát (mã %d)"),
    ("New session started: type below and press Enter.",
                         "新会话已建立：在下面输入，按 Enter 发送。",
                         "新しいセッションを開始しました：下に入力して Enter で送信。",
                         "새 세션이 시작되었습니다. 아래에 입력하고 Enter 로 보내세요.",
                         "Neue Sitzung gestartet: unten tippen und mit Enter senden.",
                         "Nouvelle session démarrée : saisissez votre texte ci-dessous puis appuyez sur Entrée.",
                         "Sesión iniciada: escribe más abajo y pulsa Enter.",
                         "Новый сеанс начат: пишите ниже и нажмите Enter.",
                         "Da bat đầu phiên mới: gõ ở bên dưới rồi nhấn Enter."),
    ("Yes",
                         "是", "はい", "예",
                         "Ja", "Oui", "Sí",
                         "Да", "Có"),
    ("No",
                         "否", "いいえ", "아니요",
                         "Nein", "Non", "No",
                         "Нет", "Không"),
    ("Question",
                         "提问", "質問", "질문",
                         "Frage", "Question", "Pregunta",
                         "Вопрос", "Câu hỏi"),
    ("Answered: %s",
                         "已答：%s", "回答済み：%s", "답변함: %s",
                         "Beantwortet: %s", "Répondu : %s", "Respondido: %s",
                         "Ответ: %s", "Đã trả lời: %s"),
    ("Question cancelled",
                         "问题已取消", "質問はキャンセルされました", "질문이 취소되었습니다",
                         "Frage abgebrochen", "Question annulée", "Pregunta cancelada",
                         "Вопрос отменён", "Đã hủy câu hỏi"),
    ("Pick an option above, or type your own answer below.",
                         "点上面的选项，或直接在下方输入你的答案。", "上の選択肢をクリックするか、下に自分の回答を入力してください。", "위의 선택지를 누르거나 아래에 직접 답을 입력하세요.",
                         "Option oben wählen oder unten eine eigene Antwort eintippen.", "Choisissez une option ci-dessus ou saisissez votre propre réponse ci-dessous.", "Elige una opción arriba o escribe tu propia respuesta abajo.",
                         "Выберите вариант выше или введите свой ответ ниже.", "Chọn một mục ở trên hoặc tự nhập câu trả lời bên dưới."),
    ("Type your answer below and press Enter.",
                         "在下方输入答案，按 Enter 提交。", "下に回答を入力して Enter で送信。", "아래에 답을 입력하고 Enter 를 누르세요.",
                         "Antwort unten eintippen und mit Enter senden.", "Saisissez votre réponse ci-dessous puis appuyez sur Entrée.", "Escribe tu respuesta abajo y pulsa Enter.",
                         "Введите ответ ниже и нажмите Enter.", "Nhập câu trả lời bên dưới rồi nhấn Enter."),
    ("Please answer yes or no (or click a button).",
                         "请回答“是”或“否”（也可以点上面的按钮）。", "「はい」か「いいえ」で答えてください（ボタンを押しても OK）。", "\"예\" 또는 \"아니요\"로 답하거나 버튼을 누르세요.",
                         "Bitte mit Ja oder Nein antworten (oder einen Knopf klicken).", "Répondez oui ou non (ou cliquez un bouton).", "Responde sí o no (o pulsa un botón).",
                         "Ответьте «да» или «нет» (или нажмите кнопку).", "Hãy trả lời Có hoặc Không (hoặc bấm nút)."),
    ("waiting for you","等你回答","あなたの番","답변 대기","wartet auf dich","en attente de vous","esperando tu respuesta","ждём ответа","chờ bạn trả lời"),
    ("Image",
                         "图片", "画像", "이미지",
                         "Bild", "Image", "Imagen",
                         "Изображение", "Ảnh"),
    ("Cannot open image: %s",
                         "打不开图片：%s", "画像を開けません：%s", "이미지를 열 수 없습니다: %s",
                         "Bild kann nicht geöffnet werden: %s", "Impossible d\'ouvrir l\'image : %s", "No se puede abrir la imagen: %s",
                         "Не удалось открыть изображение: %s", "Không mở được ảnh: %s"),
    ("Maximize",
                         "最大化", "最大化", "최대화",
                         "Maximieren", "Agrandir", "Maximizar",
                         "Развернуть", "Phóng to"),
    ("Restore",
                         "还原", "元に戻す", "이전 크기로",
                         "Wiederherstellen", "Restaurer", "Restaurar",
                         "Восстановить", "Khôi phục"),
    ("Started pi in %s", "已在 %s 启动 pi", "%s で pi を起動しました", "%s 에서 pi 를 시작했습니다", "pi in %s gestartet",
                         "pi démarré dans %s", "pi iniciado en %s", "pi запущен в %s", "Đã khởi động pi trong %s"),
    ("Failed to start pi", "启动 pi 失败", "pi の起動に失敗しました", "pi 시작에 실패했습니다",
                         "pi konnte nicht gestartet werden", "Échec du démarrage de pi", "No se pudo iniciar pi",
                         "Не удалось запустить pi", "Không khởi động được pi"),
    ("Failed to start the session process", "起新会话进程失败", "会话プロセスの起動に失敗しました", "세션 프로세스 시작에 실패했습니다",
                         "Sitzungsprozess konnte nicht gestartet werden", "Échec du démarrage du processus de session",
                         "No se pudo iniciar el proceso de sesión", "Не удалось запустить процесс сессии",
                         "Không khởi động được tiến trình phiên"),
    ("Already %d sessions running; stop one before starting another", "已经有 %d 个会话在跑，先停一个再开新的",
                         "すでに %d 件のセッションが実行中です。先に一つ止めてください", "이미 %d 개 세션이 실행 중입니다. 하나를 먼저 중지하세요",
                         "Es laufen bereits %d Sitzungen; zuerst eine beenden",
                         "%d sessions déjà en cours ; arrimez-en une d'abord",
                         "Ya hay %d sesiones en ejecución; detenga una primero",
                         "Уже выполняется %d сессий; сначала остановите одну",
                         "Đang có %d phiên chạy; hãy dừng một phiên trước khi mở thêm"),
    ("Too many sessions running at once (max 4): stop one first", "同时在跑的会话已经满了（4 个）：先停掉一个，或先点停止",
                         "同時実行の上限（4 件）に達しました。先に一つ停止してください", "동시 실행 한도(4개)에 도달했습니다. 먼저 하나를 중지하세요",
                         "Zu viele Sitzungen gleichzeitig (max. 4): zuerst eine beenden",
                         "Trop de sessions en parallèle (max 4) : arrêtez-en une d'abord",
                         "Demasiadas sesiones simultáneas (máx. 4): detenga una primero",
                         "Слишком много сессий сразу (макс. 4): сначала остановите одну",
                         "Quá nhiều phiên chạy cùng lúc (tối đa 4): hãy dừng một phiên trước"),
    ("Pick a project folder first", "请先选择一个项目文件夹", "先にプロジェクトフォルダを選択してください", "먼저 프로젝트 폴더를 선택하세요",
                         "Bitte zuerst einen Projektordner wählen", "Choisissez d'abord un dossier de projet",
                         "Elija primero una carpeta de proyecto", "Сначала выберите папку проекта",
                         "Hãy chọn thư mục dự án trước"),
    ("Model list not ready yet; try again in a moment", "模型列表尚未取得，请稍后再试",
                         "モデル一覧はまだ未取得です。少し後に再試行してください", "모델 목록을 아직 받지 않았습니다. 잠시 후 다시 시도하세요",
                         "Modeliste noch nicht bereit; bitte gleich erneut",
                         "Liste des modèles pas encore prête ; réessayez",
                         "Lista de modelos aún no preparada; reintente en un momento",
                         "Список моделей ещё не готов; попробуйте позже", "Danh sách mô hình chưa sẵn sàng; thử lại sau"),
    ("This model has no thinking levels", "该模型没有可用的思考等级", "このモデルに推論レベルはありません",
                         "이 모델에는 사용할 수 있는 사고 수준이 없습니다", "Dieses Modell hat keine Denkstufen",
                         "Ce modèle n'a pas de niveaux de raisonnement", "Este modelo no tiene niveles de razonamiento",
                         "У этой модели нет уровней размышления", "Mô hình này không có mức suy nghĩ"),
    ("Background session finished: %s", "后台会话跑完了：%s", "バックグラウンドセッション完了: %s", "백그라운드 세션 완료: %s",
                         "Sitzung im Hintergrund fertig: %s", "Session en arrière-plan terminée : %s",
                         "Sesión en segundo plano terminada: %s", "Фоновая сессия завершена: %s",
                         "Phiên nền đã xong: %s"),
    ("Background session process exited: %s", "后台会话的进程退出了：%s", "バックグラウンドセッションのプロセスが終了しました: %s",
                         "백그라운드 세션 프로세스가 종료되었습니다: %s", "Prozess der Hintergrund-Sitzung beendet: %s",
                         "Processus de session en arrière-plan terminé : %s",
                         "El proceso de la sesión en segundo plano terminó: %s", "Процесс фоновой сессии завершился: %s",
                         "Tiến trình phiên nền đã thoát: %s"),
    ("Extension request", "扩展请求", "拡張からの依頼", "확장 프로그램 요청", "Extension-Anfrage",
                         "Demande d'extension", "Solicitud de extensión", "Запрос расширения",
                         "Yêu cầu từ tiện ích mở rộng"),
    ("(background session %s) %s", "（后台会话 %s）%s", "（バックグラウンドセッション %s）%s", "(백그라운드 세션 %s) %s",
                         "(Hintergrund-Sitzung %s) %s", "(session en arrière-plan %s) %s",
                         "(sesión en segundo plano %s) %s", "(фоновая сессия %s) %s", "(phiên nền %s) %s"),
    ("Font size %d%% (screen DPI %d%%)", "字号 %d%%（屏幕 DPI %d%%）", "文字サイズ %d%%（画面 DPI %d%%）",
                         "글자 크기 %d%% (화면 DPI %d%%)", "Schriftgröße %d%% (Bildschirm-DPI %d%%)",
                         "Taille du texte %d%% (DPI écran %d%%)", "Tamaño de fuente %d%% (DPI de pantalla %d%%)",
                         "Размер текста %d%% (DPI экрана %d%%)", "Cỡ chữ %d%% (DPI màn hình %d%%)"),
    ("Font size reset: %d%% (screen DPI %d%%)", "字号已重置：%d%%（屏幕 DPI %d%%）",
                         "文字サイズをリセット：%d%%（画面 DPI %d%%）", "글자 크기 초기화: %d%% (화면 DPI %d%%)",
                         "Schriftgröße zurückgesetzt: %d%% (Bildschirm-DPI %d%%)",
                         "Taille du texte réinitialisée : %d%% (DPI écran %d%%)",
                         "Tamaño de fuente restablecido: %d%% (DPI de pantalla %d%%)",
                         "Размер текста сброшен: %d%% (DPI экрана %d%%)", "Đặt lại cỡ chữ: %d%% (DPI màn hình %d%%)"),
    ("Click the folder button (top of the left column) to pick a project folder, or the reload button to rescan sessions.",
                         "点左侧最上面的文件夹按钮选一个项目文件夹，或点刷新按钮重扫会话。", "左カラム一番上のフォルダーボタンでプロジェクトフォルダーを選択、更新ボタンでセッションを再スキャンします。",
                         "왼쪽 열 맨 위 폴더 버튼으로 프로젝트 폴더를 선택하고 새로 고침 버튼으로 세션을 다시 검색합니다.",
                         "Klicken Sie oben links auf die Schaltfläche „Ordner“, um einen Projektordner zu wählen, oder auf „Aktualisieren“, um die Sitzungen neu einzulesen.",
                         "Cliquez sur le bouton Dossier (en haut à gauche) pour choisir un dossier de projet, ou sur Actualiser pour rescanner les sessions.",
                         "Haga clic en el botón Carpeta (arriba a la izquierda) para elegir una carpeta de proyecto, o en Actualizar para reescanear sesiones.",
                         "Нажмите кнопку «Папка» (слева вверху), чтобы выбрать папку проекта, или «Обновить», чтобы пересканировать сессии.",
                         "Nhấp nút thư mục (đầu cột bên trái) để chọn thư mục dự án, hoặc nút làm mới để quét lại phiên."),
    ("New session", "新会话", "新しいセッション", "새 세션", "Neue Sitzung", "Nouvelle session", "Nueva sesión",
                         "Новая сессия", "Phiên mới"),
    ("Thinking…", "思考中…", "思考中…", "생각 중…", "Denke…", "Réflexion…", "Pensando…", "Думаю…",
                         "Đang suy nghĩ…"),
    ("Thought for %s", "已思考 %s", "%s 考えました", "%s 동안 생각했습니다", "Denkzeit %s", "Réflexion %s",
                         "Razonó %s", "Думал %s", "Đã suy nghĩ trong %s"),
    ("Thinking process", "思考过程", "思考の内容", "사고 과정", "Denkverlauf", "Raisonnement",
                         "Proceso de razonamiento", "Ход размышления", "Quá trình suy nghĩ"),
    ("Tool", "工具", "ツール", "도구", "Werkzeug", "Outil", "Herramienta", "Инструмент", "Công cụ"),
    ("Input:", "输入:", "入力:", "입력:", "Eingabe:", "Entrée :", "Entrada:", "Ввод:", "Đầu vào:"),
    ("Result:", "结果:", "結果:", "결과:", "Ergebnis:", "Résultat :", "Resultado:", "Результат:",
                         "Kết quả:"),
    ("(no record)", "（无记录）", "（記録なし）", "(기록 없음)", "(kein Eintrag)", "(aucun enregistrement)",
                         "(sin registro)", "(нет записей)", "(không có bản ghi)"),
    ("… (truncated)", "…（已截断）", "…（省略）", "…(잘림)", "… (gekürzt)", "… (tronqué)", "… (truncado)",
                         "… (обрезано)", "… (bị cắt)"),
    ("(%d earlier messages; scroll up to load them)", "（上面还有 %d 条更早的消息，继续往上滚可加载）",
                         "（さらに %d 件の過去メッセージがあります。上に滚むと読み込みます）", "(이전 메시지 %d개, 위로 스크롤하면 불러옵니다)",
                         "(%d frühere Meldungen; zum Laden nach oben scrollen)",
                         "(%d messages plus anciens ; faites défiler vers le haut)",
                         "(%d mensajes anteriores; desplace hacia arriba para cargarlos)",
                         "(ещё %d ранних сообщений; прокрутите вверх)", "(%d tin nhắn trước; cuộn lên để nạp)"),
    ("Confirm", "确认", "確認", "확인", "Bestätigen", "Confirmer", "Confirmar", "Подтвердить", "Xác nhận"),
    ("About piGui", "关于 piGui", "piGui について", "piGui 정보", "Über piGui", "À propos de piGui",
                         "Acerca de piGui", "О piGui", "Giới thiệu piGui"),
    ("Edit", "编辑", "編集", "편집", "Bearbeiten", "Modifier", "Editar", "Правка", "Sửa"),
    ("Input", "输入", "入力", "입력", "Eingabe", "Saisie", "Entrada", "Ввод", "Nhập"),
    ("Close", "关闭", "閉じる", "닫기", "Schließen", "Fermer", "Cerrar", "Закрыть", "Đóng"),
    ("Choose", "选择", "選択", "선택", "Auswahl", "Choisir", "Elegir", "Выбор", "Chọn"),
    ("OK", "确定", "決定", "확인", "OK", "OK", "OK", "OK", "OK"),
    ("Cancel", "取消", "キャンセル", "취소", "Abbrechen", "Annuler", "Cancelar", "Отмена", "Huỷ"),
    ("Choose a folder", "选择文件夹", "フォルダを選択", "폴더 선택", "Ordner wählen", "Choisir un dossier",
                         "Elegir carpeta", "Выбор папки", "Chọn một thư mục"),
    ("Interface language", "界面语言", "表示言語", "인터페이스 언어", "Oberflächensprache", "Langue de l'interface",
                         "Idioma de la interfaz", "Язык интерфейса", "Ngôn ngữ giao diện"),
    ("Interface language (%s)", "界面语言（%s）", "表示言語（%s）", "인터페이스 언어 (%s)", "Oberflächensprache (%s)",
                         "Langue de l'interface (%s)", "Idioma de la interfaz (%s)", "Язык интерфейса (%s)",
                         "Ngôn ngữ giao diện (%s)"),
    ("Interface language switched to %s", "界面语言已切到 %s", "表示言語を %s に切り替えました",
                         "인터페이스 언어를 %s (으)로 변경했습니다", "Oberflächensprache: %s", "Langue de l'interface : %s",
                         "Idioma de la interfaz: %s", "Язык интерфейса: %s", "Đã chuyển ngôn ngữ giao diện sang %s"),
    ("Language file missing: %s", "找不到语言文件：%s", "言語ファイルが見つかりません: %s", "언어 파일을 찾을 수 없습니다: %s",
                         "Sprachdatei fehlt: %s", "Fichier de langue manquant : %s", "Falta el archivo de idioma: %s",
                         "Нет файла языка: %s", "Thiếu tệp ngôn ngữ: %s"),
    ("Just now", "刚刚", "たった今", "방금", "gerade eben", "à l'instant", "ahora mismo", "только что",
                         "Vừa xong"),
    ("%lld min ago", "%lld 分钟前", "%lld 分前", "%lld분 전", "vor %lld Min.", "il y a %lld min",
                         "hace %lld min", "%lld мин назад", "%lld phút trước"),
    ("%lld h ago", "%lld 小时前", "%lld 時間前", "%lld시간 전", "vor %lld Std.", "il y a %lld h",
                         "hace %lld h", "%lld ч назад", "%lld giờ trước"),
    ("%lld day ago", "%lld 天前", "%lld 日前", "%lld일 전", "vor %lld Tag", "il y a %lld jour",
                         "hace %lld día", "%lld дн. назад", "%lld ngày trước"),
    ("%lld days ago", "%lld 天前", "%lld 日前", "%lld일 전", "vor %lld Tagen", "il y a %lld jours",
                         "hace %lld días", "%lld дн. назад", "%lld ngày trước"),
    ("pi not found. Install Pi (https://pi.dev), or set PIGUI_PI_CMD to the command to start.",
                         "找不到 pi。请安装 Pi（https://pi.dev），或设置 PIGUI_PI_CMD 指向启动命令。",
                         "pi が見つかりません。Pi（https://pi.dev）をインストールするか、PIGUI_PI_CMD を起動コマンドに設定してください。",
                         "pi 를 찾을 수 없습니다. Pi(https://pi.dev)를 설치하거나 PIGUI_PI_CMD 를 시작 명령으로 설정하세요.",
                         "pi nicht gefunden. Installieren Sie Pi (https://pi.dev) oder setzen Sie PIGUI_PI_CMD auf den Startbefehl.",
                         "pi introuvable. Installez Pi (https://pi.dev) ou définissez PIGUI_PI_CMD sur la commande de lancement.",
                         "No se encuentra pi. Instale Pi (https://pi.dev) o defina PIGUI_PI_CMD con el comando de inicio.",
                         "pi не найден. Установите Pi (https://pi.dev) или укажите команду запуска в PIGUI_PI_CMD.",
                         "Không tìm thấy pi. Hãy cài Pi (https://pi.dev), hoặc đặt PIGUI_PI_CMD thành lệnh khởi động."),
    ("Failed to create the pipe.", "创建管道失败。", "パイプの作成に失敗しました。", "파이프 생성 실패.",
                         "Erstellen der Pipe fehlgeschlagen.", "Échec de la création du pipe.",
                         "No se pudo crear la tubería.", "Не удалось создать канал.", "Không tạo được đường ống."),
    ("Project folder does not exist (it may have been deleted):\n%s",
                         "项目目录不存在（可能已被删除）：\n%s",
                         "プロジェクトフォルダが存在しません（削除された可能性があります）:\n%s",
                         "프로젝트 폴더가 존재하지 않습니다(삭제되었을 수 있음):\n%s",
                         "Der Projektordner existiert nicht (möglicherweise gelöscht):\n%s",
                         "Le dossier du projet n'existe pas (il a peut-être été supprimé) :\n%s",
                         "La carpeta del proyecto no existe (puede que se haya eliminado):\n%s",
                         "Папка проекта не существует (возможно, она была удалена):\n%s",
                         "Thư mục dự án không tồn tại (có thể đã bị xóa):\n%s"),
    ("Failed to start pi (%lu):\n%s", "启动 pi 失败（%lu）：\n%s", "pi の起動に失敗しました（%lu）:\n%s",
                         "pi 시작 실패 (%lu):\n%s", "Start von pi fehlgeschlagen (%lu):\n%s",
                         "Échec du démarrage de pi (%lu) :\n%s", "Error al iniciar pi (%lu):\n%s",
                         "Не удалось запустить pi (%lu):\n%s", "Không khởi động được pi (%lu):\n%s"),
    ("Starting processes is not implemented on this platform yet (Windows first).",
                         "当前版本尚未在此平台实现进程启动（Windows 优先）。", "このプラットフォームでのプロセス起動はまだ未実装です（まず Windows）。",
                         "이 플랫폼에서의 프로세스 시작은 아직 구현되지 않았습니다 (Windows 우선).",
                         "Prozessstart ist auf dieser Plattform noch nicht implementiert (zuerst Windows).",
                         "Le lancement de processus n'est pas encore implémenté sur cette plateforme (Windows d'abord).",
                         "Iniciar procesos aún no está implementado en esta plataforma (primero Windows).",
                         "Запуск процессов на этой платформе ещё не реализован (сначала Windows).",
                         "Chưa hỗ trợ khởi động tiến trình trên nền tảng này (ưu tiên Windows trước)."),
    ("piGui %s · a GUI for the pi agent", "piGui %s · pi 代理的图形界面", "piGui %s · pi エージェントの GUI",
                         "piGui %s · pi 에이전트 GUI", "piGui %s · GUI für den pi-Agenten",
                         "piGui %s · interface pour l'agent pi", "piGui %s · interfaz del agente pi",
                         "piGui %s · интерфейс для агента pi", "piGui %s · giao diện cho pi agent"),
    ("Sessions folder", "会话目录", "セッションフォルダ", "세션 폴더", "Sitzungsordner", "Dossier des sessions",
                         "Carpeta de sesiones", "Папка сессий", "Thư mục phiên"),
    ("Current project", "当前项目", "現在のプロジェクト", "현재 프로젝트", "Aktuelles Projekt", "Projet actuel",
                         "Proyecto actual", "Текущий проект", "Dự án hiện tại"),
    ("How pi starts", "pi 启动方式", "pi の起動コマンド", "pi 시작 방법", "pi-Startbefehl",
                         "Commande de lancement de pi", "Comando de inicio de pi", "Команда запуска pi",
                         "Cách pi khởi động"),
    ("Log file (send this if it will not open)", "日志（打不开/闪退时发这份文件）",
                         "ログファイル（起動しない・落ちたときはこれを送ってください）", "로그 파일 (열리지 않으면 이 파일을 보내세요)",
                         "Protokolldatei (bei Problemen bitte schicken)",
                         "Fichier de journal (à envoyer en cas de problème)",
                         "Archivo de registro (envíelo si no arranca)",
                         "Файл журнала (пришлите его, если не открывается)",
                         "Tệp nhật ký (gửi tệp này nếu app không mở được)"),
    ("Language: %s (the 🌐 button on the left changes it)", "界面语言：%s（点左边的 🌐 可以换）",
                         "表示言語：%s（左の 🌐 で変更）", "언어: %s (왼쪽 🌐 로 변경)", "Sprache: %s (über die 🌐-Schaltfläche links)",
                         "Langue : %s (bouton 🌐 à gauche)", "Idioma: %s (botón 🌐 a la izquierda)",
                         "Язык: %s (кнопка 🌐 слева)", "Ngôn ngữ: %s (nút 🌐 bên trái để đổi)"),
    ("Shortcuts:", "快捷键：", "ショートカット:", "단축키:", "Tastenkürzel:", "Raccourcis :", "Atajos:",
                         "Сочетания клавиш:", "Phím tắt:"),
    ("  Enter sends (queued while a turn is running)", "  Enter 发送（正在跑就自动排队，不抢当前那轮）",
                         "  Enter 送信（実行中は自動でキュー入り）", "  Enter 전송 (실행 중이면 자동 대기)",
                         "  Enter sendet (wird eingereiht, wenn ein Durchgang läuft)",
                         "  Enter envoie (mis en file pendant un tour)", "  Enter envía (se encola durante un turno)",
                         "  Enter — отправить (в очередь, если ход идёт)",
                         "  Enter gửi (xếp hàng khi đang có lượt chạy)"),
    ("  Shift+Enter newline  ·  Esc stops", "  Shift+Enter 换行  ·  Esc 停止",
                         "  Shift+Enter 改行  ·  Esc 停止", "  Shift+Enter 줄바꿈  ·  Esc 중지",
                         "  Shift+Enter neue Zeile  ·  Esc stoppt", "  Shift+Enter saut de ligne  ·  Esc arrête",
                         "  Shift+Enter salto  ·  Esc detiene", "  Shift+Enter — перенос  ·  Esc — стоп",
                         "  Shift+Enter xuống dòng  ·  Esc dừng"),
    ("  Ctrl+V pastes attachments (files / screenshots)", "  Ctrl+V 粘贴附件（复制的文件 / 截图）",
                         "  Ctrl+V で添付を貼り付け（ファイル / スクリーンショット）", "  Ctrl+V 첨부 붙여넣기 (파일 / 화면 캡처)",
                         "  Ctrl+V fügt Anhänge ein (Dateien / Screenshots)",
                         "  Ctrl+V colle des pièces jointes (fichiers / captures)",
                         "  Ctrl+V pega adjuntos (archivos / capturas)",
                         "  Ctrl+V — вставить вложения (файлы / снимки экрана)",
                         "  Ctrl+V dán tệp đính kèm (tệp / ảnh chụp)"),
    ("  Ctrl+= / Ctrl+- / Ctrl+0 zoom the text", "  Ctrl+= / Ctrl+- / Ctrl+0 缩放字号",
                         "  Ctrl+= / Ctrl+- / Ctrl+0 文字サイズ変更", "  Ctrl+= / Ctrl+- / Ctrl+0 글자 크기",
                         "  Ctrl+= / Ctrl+- / Ctrl+0 skalieren", "  Ctrl+= / Ctrl+- / Ctrl+0 zoom du texte",
                         "  Ctrl+= / Ctrl+- / Ctrl+0 escala del texto", "  Ctrl+= / Ctrl+- / Ctrl+0 — масштаб текста",
                         "  Ctrl+= / Ctrl+- / Ctrl+0 phóng to chữ"),
    ("  The folder button (top of the left column) or Ctrl+O picks a project folder",
                         "  左侧最上面的文件夹按钮，或 Ctrl+O：选一个项目文件夹", "  左カラム一番上のフォルダーボタン、または Ctrl+O でプロジェクトフォルダーを選択",
                         "  왼쪽 열 맨 위 폴더 버튼 또는 Ctrl+O로 프로젝트 폴더를 선택",
                         "  Schaltfläche „Ordner“ (links oben) oder Strg+O wählt einen Projektordner",
                         "  Le bouton Dossier (en haut de la colonne de gauche) ou Ctrl+O choisit un dossier de projet",
                         "  El botón Carpeta (arriba a la izquierda) o Ctrl+O elige una carpeta de proyecto",
                         "  Кнопка «Папка» (слева вверху) или Ctrl+O выбирает папку проекта",
                         "  Nút thư mục (đầu cột trái) hoặc Ctrl+O chọn thư mục dự án"),
    ("  Ctrl+N starts a new chat in the current project", "  Ctrl+N 在当前项目里新建会话",
                         "  Ctrl+N で現在のプロジェクトに新セッション", "  Ctrl+N 현재 프로젝트에 새 세션",
                         "  Strg+N startet eine neue Sitzung im aktuellen Projekt",
                         "  Ctrl+N nouvelle session dans le projet actuel",
                         "  Ctrl+N inicia una sesión en el proyecto actual", "  Ctrl+N — новая сессия в текущем проекте",
                         "  Ctrl+N mở chat mới trong dự án hiện tại"),
    ("  Left column, top to bottom: folder, rescan sessions, language, about",
                         "  左边一列从上到下：选文件夹、重扫会话、界面语言、关于", "  左カラムは上から：フォルダー、セッション再スキャン、言語、情報",
                         "  왼쪽 열은 위에서 아래로: 폴더, 세션 다시 검색, 언어, 정보",
                         "  Linke Spalte von oben nach unten: Ordner, Sitzungen neu einlesen, Sprache, Info",
                         "  Colonne de gauche, de haut en bas : dossier, rescanner les sessions, langue, à propos",
                         "  Columna izquierda, de arriba abajo: carpeta, reescanear sesiones, idioma, información",
                         "  Левая колонка сверху вниз: папка, пересканировать сессии, язык, справка",
                         "  Cột trái, từ trên xuống: thư mục, quét lại phiên, ngôn ngữ, giới thiệu"),
    ("  Sidebar: + on a project row = new chat in that folder; click a project name to collapse",
                         "  侧栏：项目行右边的 + = 在这个文件夹下新建会话；点项目名 = 折叠/展开", "  サイドバー：プロジェクト行の + = そのフォルダで新セッション；名前をクリックで畳む",
                         "  사이드바: 프로젝트 행의 + = 그 폴더에서 새 세션; 이름을 클릭하면 접기",
                         "  Seitenleiste: + an einer Projektzeile = neue Sitzung in diesem Ordner; Name klicken zum Einklappen",
                         "  Barre latérale : + sur une ligne projet = nouvelle session dans ce dossier ; cliquer le nom pour replier",
                         "  Barra lateral: + en una fila de proyecto = nueva sesión en esa carpeta; clic en el nombre para plegar",
                         "  Панель: + в строке проекта = новая сессия в этой папке; клик по имени — свернуть",
                         "  Thanh bên: dấu + trên hàng dự án = chat mới trong thư mục đó; nhấp tên dự án để thu gọn"),
    ("Rendering", "渲染", "レンダリング", "렌더링", "Rendering", "Rendu", "Renderizado", "Рендеринг",
                         "Kết xuất"),
    ("Rendering: software backend (awtk_be_soft.dll, CPU raster). Used when there is no GPU driver, on remote desktop or in a VM; the UI is the same (color emoji included). To force GPU: set AWTK_BACKEND=gl3.",
                         "渲染：软件后端（awtk_be_soft.dll，CPU 光栅化）。没显卡驱动 / 远程桌面 / 虚拟机就走这条路，界面一样（彩色 emoji 也画）。想换回 GPU：设环境变量 AWTK_BACKEND=gl3。",
                         "レンダリング：ソフトウェアバックエンド（awtk_be_soft.dll、CPU ラスタライズ）。GPU ドライバがない環境・リモートデスクトップ・仮想マシンではこちらになり、UI は同じです（カラー emoji も描画）。GPU 固定は AWTK_BACKEND=gl3。",
                         "렌더링: 소프트웨어 백엔드(awtk_be_soft.dll, CPU 래스터). GPU 드라이버가 없거나 원격 데스크톱/가상 머신이면 이 경로를 사용하며 UI 는 동일합니다(컬러 이모지도 그림). GPU 강제: AWTK_BACKEND=gl3.",
                         "Rendering: Software-Backend (awtk_be_soft.dll, CPU-Raster). Kommt ohne GPU-Treiber, per Remote-Desktop oder in VMs zum Einsatz; die Oberfläche ist identisch (farbige Emoji inklusive). GPU erzwingen: AWTK_BACKEND=gl3.",
                         "Rendu : backend logiciel (awtk_be_soft.dll, rastérisation CPU). Utilisé sans pilote GPU, en bureau à distance ou en machine virtuelle ; l'interface est identique (emoji couleur compris). Pour forcer le GPU : AWTK_BACKEND=gl3.",
                         "Renderizado: backend de software (awtk_be_soft.dll, rasterizado por CPU). Se usa sin controlador GPU, en escritorio remoto o máquinas virtuales; la interfaz es igual (emoji a color incluidos). Para forzar GPU: AWTK_BACKEND=gl3.",
                         "Рендеринг: программный бэкенд (awtk_be_soft.dll, растеризация CPU). Используется без драйвера GPU, в удалённом столе или виртуалке; интерфейс тот же (цветные эмодзи тоже). Принудительный GPU: AWTK_BACKEND=gl3.",
                         "Kết xuất: backend phần mềm (awtk_be_soft.dll, vẽ bằng CPU). Dùng khi không có trình điều khiển GPU, khi điều khiển từ xa hoặc trong máy ảo; giao diện vẫn như nhau (kể cả emoji màu). Muốn buộc dùng GPU: đặt AWTK_BACKEND=gl3."),
    ("Rendering: GPU backend (awtk_be_gl3.dll, OpenGL). Falls back to awtk_be_soft.dll (CPU) when OpenGL is not good enough. To force software: set PIGUI_SOFT=1.",
                         "渲染：GPU 后端（awtk_be_gl3.dll，OpenGL）。OpenGL 不够时自动换 awtk_be_soft.dll（CPU 画）。想强制走软件渲染：设环境变量 PIGUI_SOFT=1。",
                         "レンダリング：GPU バックエンド（awtk_be_gl3.dll、OpenGL）。OpenGL が条件に合わない場合は awtk_be_soft.dll（CPU）に自動で切り替わります。ソフト強制は PIGUI_SOFT=1。",
                         "렌더링: GPU 백엔드(awtk_be_gl3.dll, OpenGL). OpenGL 이 충분하지 않으면 자동으로 awtk_be_soft.dll(CPU) 로 전환합니다. 소프트웨어 강제: PIGUI_SOFT=1.",
                         "Rendering: GPU-Backend (awtk_be_gl3.dll, OpenGL). Wenn OpenGL nicht ausreicht, wird automatisch auf awtk_be_soft.dll (CPU) gewechselt. Software erzwingen: PIGUI_SOFT=1.",
                         "Rendu : backend GPU (awtk_be_gl3.dll, OpenGL). Bascule automatiquement sur awtk_be_soft.dll (CPU) si OpenGL ne suffit pas. Pour forcer le logiciel : PIGUI_SOFT=1.",
                         "Renderizado: backend GPU (awtk_be_gl3.dll, OpenGL). Cambia automáticamente a awtk_be_soft.dll (CPU) si OpenGL no basta. Para forzar software: PIGUI_SOFT=1.",
                         "Рендеринг: GPU-бэкенд (awtk_be_gl3.dll, OpenGL). При недостаточном OpenGL автоматически переключается на awtk_be_soft.dll (CPU). Принудительный софт: PIGUI_SOFT=1.",
                         "Kết xuất: backend GPU (awtk_be_gl3.dll, OpenGL). Tự bù sang awtk_be_soft.dll (CPU) khi OpenGL không đủ tốt. Muốn buộc dùng phần mềm: đặt PIGUI_SOFT=1."),
    ("Fonts are read from the system font folders at runtime (no fonts are shipped); fallback per code point.",
                         "字体：运行时从系统字体目录读取（不打包任何字体）；逐码点回退。", "フォント：実行時にシステムフォントフォルダから読みます（フォント同梱なし）。コードポイントごとにフォールバック。",
                         "글꼴: 실행 시 시스템 글꼴 폴더에서 읽습니다(글꼴 번들 없음). 코드포인트별로 대체.",
                         "Schriften werden zur Laufzeit aus den Schriftordnern des Systems gelesen (keine Schriften mitgeliefert); Rückfall pro Codepunkt.",
                         "Polices lues dans les dossiers de polices du système à l'exécution (aucune police livrée) ; repli par point de code.",
                         "Las fuentes se leen de las carpetas del sistema en tiempo de ejecución (sin fuentes incluidas); alternativa por punto de código.",
                         "Шрифты читаются из системных папок во время работы (шрифты не поставляются); подстановка по кодовой точке.",
                         "Phông chữ được đọc từ thư mục phông chữ của hệ thống khi chạy (không kèm phông chữ); bù theo từng ký tự."),
    ("UI font", "正文", "本文", "본문", "Textschrift", "Police du texte", "Fuente de texto",
                         "Основной шрифт", "Phông giao diện"),
    ("Mono font", "等宽", "等幅", "고정폭", "Breitenschrift", "Police à chasse fixe",
                         "Fuente monoespaciada", "Моноширинный шрифт", "Phông đơn rộng"),
    ("Bold font", "粗体", "太字", "굵게", "Fettschrift", "Police en gras", "Fuente negrita", "Полужирный",
                         "Phông đậm"),
    ("Symbols font", "符号", "記号", "기호", "Symbolschrift", "Police de symboles", "Fuente de símbolos",
                         "Символьный шрифт", "Phông ký hiệu"),
    ("Mono emoji font", "黑白 emoji", "白黒 emoji", "흑백 이모지", "Mono-Emoji-Schrift",
                         "Police emoji monochrome", "Fuente emoji monocroma", "Ч/б эмодзи", "Phông emoji đơn rộng"),
    ("Color emoji font", "彩色 emoji", "カラー emoji", "컬러 이모지", "Farb-Emoji-Schrift",
                         "Police emoji couleur", "Fuente emoji a color", "Цветные эмодзи", "Phông emoji màu"),
    ("(built-in default)", "（内置默认）", "（内蔵デフォルト）", "(기본 내장)", "(Standard integriert)",
                         "(par défaut intégré)", "(predeterminada integrada)", "(встроенный)", "(mặc định sẵn)"),
    ("(no Bold face on this system; titles are not bolded)", "（系统没有 Bold face，标题不加粗）",
                         "（このシステムに Bold face がなく、太字になりません）", "(이 시스템에 Bold face 가 없어 굵게 표시되지 않음)",
                         "(keine Bold-Variante auf diesem System; Titel nicht fett)",
                         "(pas de variante grasse sur ce système ; titres non gras)",
                         "(no hay variante negrita en este sistema; títulos sin negrita)",
                         "(в системе нет Bold-начертания; заголовки не жирные)",
                         "(hệ thống không có face Bold; tiêu đề không đậm)"),
    ("(none)", "（无）", "（なし）", "(없음)", "(keine)", "(aucune)", "(ninguna)", "(нет)", "(không)"),
    ("Keep scrolling with the mouse wheel to see the rest.", "下面看不完可以用鼠标滚轮继续滚。",
                         "最後まで見えない場合はマウスホイールでスクロールしてください。", "다 보이지 않으면 마우스 휠로 스크롤하세요.",
                         "Mit dem Mausrad weiter scrollen, um den Rest zu sehen.",
                         "Faites défiler à la molette pour voir la suite.", "Desplácese con la rueda para ver el resto.",
                         "Прокручивайте колесом, чтобы увидеть остальное.", "Cuộn tiếp bằng chuột để xem phần còn lại."),
    ("Color emoji: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
                         "彩色 emoji 图形：Twemoji © X Inc.，CC-BY 4.0（github.com/mozilla/twemoji-colr）",
                         "カラー emoji: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
                         "컬러 이모지: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
                         "Farb-Emoji: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
                         "Emoji couleur : Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
                         "Emoji a color: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
                         "Цветные эмодзи: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)",
                         "Emoji màu: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)"),
    ("Built-in fallback fonts: AWTK default.ttf / default_full.ttf",
                         "内置回退字体：AWTK default.ttf / default_full.ttf",
                         "内蔵フォールバックフォント: AWTK default.ttf / default_full.ttf",
                         "기본 대체 글꼴: AWTK default.ttf / default_full.ttf",
                         "Integrierte Ausweichschriften: AWTK default.ttf / default_full.ttf",
                         "Polices de repli intégrées : AWTK default.ttf / default_full.ttf",
                         "Fuentes alternativas integradas: AWTK default.ttf / default_full.ttf",
                         "Встроенные запасные шрифты: AWTK default.ttf / default_full.ttf",
                         "Phông bù sẵn: AWTK default.ttf / default_full.ttf"),
    ("Move to trash", "挪到回收", "ゴミ箱へ移動", "휴지통으로 이동", "In den Papierkorb",
                         "Déplacer vers la corbeille", "Mover a la papelera", "В корзину", "Chuyển vào thùng rác"),
    ("Undo last delete (%d)", "撤销刚才的删除（%d）", "前回の削除を取り消す (%d)", "방금 삭제 실행 취소 (%d)",
                         "Letzte Löschung rückgängig (%d)", "Annuler la dernière suppression (%d)",
                         "Deshacer la última eliminación (%d)", "Отменить последнее удаление (%d)",
                         "Hoàn tác lần xoá trước (%d)"),
    ("Restored %d session(s).", "放回去 %d 个会话。", "%d 件復元しました。", "%d개 되돌림.",
                         "%d Sitzung(en) wiederhergestellt.", "%d session(s) restaurée(s).", "Restauradas %d sesiones.",
                         "Восстановлено сессий: %d.", "Đã khôi phục %d phiên."),
    ("Could not restore the session file.", "会话文件放不回去。", "セッションファイルを復元できませんでした.", "세션 파일을 되돌리지 못함.",
                         "Die Sitzungsdatei konnte nicht wiederhergestellt werden.",
                         "Impossible de restaurer le fichier de session.", "No se pudo restaurar el archivo de sesión.",
                         "Не удалось восстановить файл сессии.", "Không khôi phục được tệp phiên."),
    ("%d sessions running", "%d 个会话在跑这一轮", "%d 件の会話が実行中", "세션 %d개 실행 중", "%d Sitzungen laufen", "%d conversations en cours", "%d sesiones en ejecución", "Выполняется сессий: %d", "%d phiên đang chạy"),
    ("opened", "已打开", "起動済み", "열림", "geöffnet", "ouvert", "abierta", "открыта", "đã mở"),
    ("not open", "没打开", "未起動", "미실행", "nicht geöffnet", "non ouverte", "no abierta", "не открыта", "chưa mở"),
    ("Undo", "撤销", "元に戻す", "실행 취소", "Rückgängig", "Annuler", "Deshacer", "Отменить", "Hoàn tác"),
    ("Delete (move to trash)", "删除（挪到回收）", "削除（ゴミ箱へ）", "삭제(휴지통으로)", "Löschen (in den Papierkorb)", "Supprimer (vers la corbeille)", "Eliminar (a la papelera)", "Удалить (в корзину)", "Xoá (vào thùng rác)"),
    ("Delete \"%s\"?", "删除「%s」？", "「%s」を削除しますか？", "\"%s\" 삭제?", "\"%s\" löschen?", "Supprimer « %s » ?", "¿Eliminar \"%s\"?", "Удалить «%s»?", "Xoá \"%s\"?"),
    # 聊天区拖选复制（代码块右上角按钮 + 右键菜单 + Ctrl+C）
    ("Copy", "复制", "コピー", "복사", "Kopieren", "Copier", "Copiar", "Копировать", "Sao chép"),
    ("Copied", "已复制", "コピーしました", "복사됨", "Kopiert", "Copié", "Copiado", "Скопировано", "Đã sao chép"),
    ("Copy selection", "复制选区", "選択をコピー", "선택 복사", "Auswahl kopieren", "Copier la sélection",
                         "Copiar la selección", "Копировать выделенное", "Sao chép vùng chọn"),
    ("Copy message", "复制这条消息", "このメッセージをコピー", "이 메시지 복사", "Nachricht kopieren",
                         "Copier le message", "Copiar el mensaje", "Копировать сообщение", "Sao chép tin nhắn"),
    ("Copied to clipboard", "已复制到剪贴板", "クリップボードにコピーしました", "클립보드로 복사됨",
                         "In die Zwischenablage kopiert", "Copié dans le presse-papiers",
                         "Copiado al portapapeles", "Скопировано в буфер обмена", "Đã sao chép vào bảng nhớ"),
    ("They go to the trash folder, not deleted.", "会挪进回收目录，不是真删。", "ゴミ箱に移動します（完全削除ではない）。", "휴지통으로 이동합니다(완전 삭제 아님).", "Sie wandern in den Papierkorb, nicht gelöscht.", "Ils vont dans la corbeille, sans être supprimés.", "Van a la papelera, no se eliminan.", "Они попадут в корзину, не удаляются.", "Chúng vào thùng rác, không bị xoá."),
    ("%d of them are running; stopping will interrupt them.", "其中 %d 个正在跑这一轮，停止会打断它们。", "%d 件は実行中です。停止すると中断します。", "%d개가 실행 중입니다. 중지하면 중단됩니다.", "%d davon laufen; Stoppen unterbricht sie.", "%d sont en cours ; arrêter les interrompra.", "%d se están ejecutando; detener las interrumpirá.", "%d выполняются; остановка прервёт их.", "%d đang chạy; dừng sẽ cắt ngang chúng."),
    ("Stop pi", "停止 pi", "pi を停止", "pi 중지", "pi stoppen", "Arrêter pi", "Detener pi", "Остановить pi", "Dừng pi"),
    ("Stop pi (will interrupt this run)", "停止 pi（会打断这一轮）", "pi を停止（この実行を中断）", "pi 중지(이 실행을 중단)", "pi stoppen (unterbricht diese Runde)", "Arrêter pi (interrompra l’exécution en cours)", "Detener pi (interrumpirá esta vuelta)", "Остановить pi (прервёт текущий ход)", "Dừng pi (sẽ cắt ngang lượt này)"),
    ("Stop this project's pi (%d)", "停止这个项目里的 pi（%d）", "このプロジェクトの pi を停止（%d）", "이 프로젝트의 pi 중지(%d)", "pi dieses Projekts stoppen (%d)", "Arrêter le pi de ce projet (%d)", "Detener el pi de este proyecto (%d)", "Остановить pi этого проекта (%d)", "Dừng pi của dự án này (%d)"),
    ("Stop only", "只停止", "停止のみ", "중지만", "Nur stoppen", "Arrêter seulement", "Solo detener", "Только остановить", "Chỉ dừng"),
    ("Stop \"%s\"'s pi?", "停止「%s」的 pi？", "「%s」の pi を停止しますか？", "\"%s\"의 pi 중지?", "pi von \"%s\" stoppen?", "Arrêter le pi de « %s » ?", "¿Detener el pi de \"%s\"?", "Остановить pi для «%s»?", "Dừng pi của \"%s\"?"),
    ("Stop pi for %d sessions?", "停止 %d 个会话的 pi？", "%d 件の会話の pi を停止しますか？", "세션 %d개의 pi 중지?", "pi von %d Sitzungen stoppen?", "Arrêter le pi de %d conversations ?", "¿Detener el pi de %d sesiones?", "Остановить pi для %d сессий?", "Dừng pi của %d phiên?"),
    ("Stop this run", "停止这一轮", "この実行を停止", "이 실행 중지", "Diese Runde stoppen", "Interrompre cette exécution", "Detener esta vuelta", "Остановить этот ход", "Dừng lượt này"),
    ("It is running this turn. Stopping will interrupt it; what was already generated stays, and the session file is untouched.", "它正在跑这一轮。停止会打断它，已经生成的部分会留下，会话文件不动。", "このターンを実行中です。停止すると中断しますが、既に生成された部分は残り、会話ファイルはそのままです。", "지금 이 턴을 실행 중입니다. 중지하면 중단되지만 이미 생성된 내용은 남고 대화 파일은 그대로입니다.", "Es läuft gerade diese Runde. Stoppen unterbricht sie; bereits Erzeugtes bleibt, die Sitzungsdatei bleibt unverändert.", "Cette exécution est en cours. Arrêter l’interrompra ; ce qui est déjà généré reste, le fichier de session n’est pas touché.", "Está ejecutando esta vuelta; detener la interrumpirá, lo ya generado queda y el archivo de sesión no se toca.", "Сейчас идёт этот ход. Остановка прервёт его; уже созданное сохранится, файл сессии не изменится.", "Nó đang chạy lượt này. Dừng sẽ cắt ngang; phần đã tạo vẫn giữ, tệp phiên không bị sao."),
    ("After stopping you can keep sending messages, or delete it.", "停止后还可以接着发消息，也可以直接删。", "停止後もメッセージを送れます。削除もできます。", "중지 후에도 메시지를 보낼 수 있고, 삭제할 수도 있습니다.", "Nach dem Stoppen können Sie weiterschreiben oder löschen.", "Après l’arrêt vous pouvez continuer à écrire ou supprimer.", "Después de detener puede seguir escribiendo o eliminar.", "После остановки можно продолжать переписку или удалить.", "Sau khi dừng vẫn có thể gửi tin nhắn, hoặc xoá."),
    ("Stopped pi for %d session(s); session files are kept.", "已停止 %d 个会话的 pi（会话文件保留）", "%d 件の会話の pi を停止しました（会話ファイルは保持）", "세션 %d개의 pi를 중지했습니다(대화 파일 유지).", "pi von %d Sitzungen gestoppt; Dateien bleiben.", "Pi arrêté pour %d conversation(s) ; fichiers conservés.", "Se detuvo el pi de %d sesión(es); los archivos se conservan.", "pi остановлен для %d сессий; файлы сохранены.", "Đã dừng pi của %d phiên; tệp phiên vẫn giữ."),
    (" (%d were not open)", "（%d 个本来没开）", "（%d 件は未起動）", "(%d개는 실행 중이 아님)", " (%d waren nicht geöffnet)", " (%d n’étaient pas ouverts)", " (%d no estaban abiertos)", " (%d не были открыты)", " (%d chưa mở)"),
    ("The session is not open; nothing to stop.", "会话没打开，没什么可停。", "会話は起動していません。停止するものはありません。", "세션이 실행 중이 아닙니다. 중지할 게 없습니다.", "Die Sitzung ist nicht geöffnet; es gibt nichts zu stoppen.", "La conversation n’est pas ouverte ; rien à arrêter.", "La sesión no está abierta; nada que detener.", "Сессия не открыта; останавливать нечего.", "Phiên chưa mở; chẳng có gì để dừng."),
    ("Deleted \"%s\"", "已删除「%s」", "「%s」を削除しました", "\"%s\" 삭제됨", "\"%s\" gelöscht", "« %s » supprimée", "«%s» eliminada", "«%s» удалена", "Đã xoá \"%s\""),
    ("Deleted %d sessions", "已删除 %d 个会话", "%d 件の会話を削除しました", "세션 %d개 삭제됨", "%d Sitzungen gelöscht", "%d conversations supprimées", "%d sesiones eliminadas", "Удалено сессий: %d", "Đã xoá %d phiên"),
    (" · pi closed for it", " · 已关闭它的 pi", " · pi を終了しました", " · pi 종료됨", " · pi wurde beendet", " · pi fermé", " · pi cerrado", " · pi закрыт", " · đã đóng pi"),
    ("Open", "打开", "開く", "열기", "Öffnen", "Ouvrir", "Abrir", "Открыть", "Mở"),
    (" (%d could not be deleted)", "（%d 个没删掉）", "（%d 件削除失敗）", "(%d개는 삭제 못 함)", " (%d konnten nicht gelöscht werden)", " (%d n'ont pas pu être supprimées)", " (%d no se pudieron eliminar)", " (%d не удалось удалить)", " (%d không xoá được)"),
    ("Open project folder…", "选项目文件夹…", "プロジェクトフォルダを開く…", "프로젝트 폴더 다는…", "Projektordner öffnen…", "Ouvrir un dossier de projet…", "Abrir carpeta de proyecto…", "Открыть папку проекта…", "Mở thư mục dự án…"),
    ("Refresh list", "刷新列表", "一覧を更新", "목록 새로고침", "Liste aktualisieren", "Actualiser la liste", "Actualizar lista", "Обновить список", "Làm mới danh sách"),
    ("The session file is gone.", "会话文件已经不在了。", "会話ファイルがありません。", "대화 파일이 없습니다.", "Die Sitzungsdatei existiert nicht mehr.", "Le fichier de session a disparu.", "El archivo de sesión ya no existe.", "Файл сессии больше не существует.", "Tệp phiên không còn nữa."),
    ("Rename…", "重命名…", "名前を変更…", "이름 바꾸기…", "Umbenennen…", "Renommer…", "Renombrar…", "Переименовать…", "Đổi tên…"),
    ("Rename session", "重命名会话", "会話の名前を変更", "세션 이름 바꾸기", "Sitzung umbenennen", "Renommer la conversation", "Renombrar sesión", "Переименовать сессию", "Đổi tên phiên"),
    ("Session renamed", "会话已重命名", "会話名を変更しました", "세션 이름이 변경됨", "Sitzung umbenannt", "Conversation renommée", "Sesión renombrada", "Сессия переименована", "Đã đổi tên phiên"),
    ("Node.js / npm not found. Install Node.js (https://nodejs.org) first, then try again.", "未找到 Node.js / npm。请先安装 Node.js（https://nodejs.org），然后重试。", "Node.js / npm が見つかりません。先に Node.js (https://nodejs.org) をインストールして再試行してください。", "Node.js / npm을 찾을 수 없습니다. 먼저 Node.js(https://nodejs.org)를 설치한 후 다시 시도하세요.", "Node.js / npm nicht gefunden. Bitte zuerst Node.js (https://nodejs.org) installieren und erneut versuchen.", "Node.js / npm introuvable. Installez d'abord Node.js (https://nodejs.org), puis réessayez.", "No se encontró Node.js / npm. Instale primero Node.js (https://nodejs.org) e inténtelo de nuevo.", "Node.js / npm не найдены. Сначала установите Node.js (https://nodejs.org), затем повторите попытку.", "Không tìm thấy Node.js / npm. Hãy cài đặt Node.js (https://nodejs.org) trước rồi thử lại."),
    ("Failed to start the installer process.", "无法启动安装进程。", "インストーラーを起動できませんでした。", "설치 프로세스를 시작하지 못했습니다.", "Installationsprozess konnte nicht gestartet werden.", "Impossible de lancer le processus d'installation.", "No se pudo iniciar el proceso de instalación.", "Не удалось запустить процесс установки.", "Không thể khởi chạy trình cài đặt."),
    ("Install pi", "安装 pi", "pi をインストール", "pi 설치", "pi installieren", "Installer pi", "Instalar pi", "Установить pi", "Cài đặt pi"),
    ("Installing…", "正在安装…", "インストール中…", "설치 중…", "Installiere…", "Installation…", "Instalando…", "Установка…", "Đang cài đặt…"),
    ("Retry install", "重试安装", "再試行", "다시 설치", "Erneut installieren", "Réessayer", "Reintentar", "Повторить", "Thử lại"),
    ("pi is not installed. Click Install to install it via npm.", "检测到未安装 pi，点击「安装 pi」即可通过 npm 自动安装。", "pi が見つかりません。「インストール」を押すと npm で自動インストールします。", "pi가 설치되어 있지 않습니다. 설치를 눌러 npm으로 자동 설치하세요.", "pi ist nicht installiert. Klicken Sie auf Installieren, um es per npm einzurichten.", "pi n'est pas installé. Cliquez sur Installer pour l'installer via npm.", "pi no está instalado. Haz clic en Instalar para instalarlo mediante npm.", "pi не установлен. Нажмите «Установить», чтобы установить через npm.", "Chưa cài đặt pi. Nhấn Cài đặt để cài tự động qua npm."),
    ("Installing pi… (see progress log above)", "正在安装 pi…（上方实时显示安装进度）", "pi をインストール中…（上に進捗ログを表示）", "pi 설치 중… (위 로그에서 진행 상황 확인)", "pi wird installiert… (Fortschritt oben im Protokoll)", "Installation de pi… (voir le journal ci-dessus)", "Instalando pi… (ver el registro arriba)", "Установка pi… (ход установки показан выше)", "Đang cài đặt pi… (xem tiến trình ở trên)"),
    ("Installation failed. Check the log above and retry.", "安装失败，请查看上方日志后重试。", "インストールに失敗しました。上のログを確認して再試行してください。", "설치에 실패했습니다. 위 로그를 확인하고 다시 시도하세요.", "Installation fehlgeschlagen. Protokoll oben prüfen und erneut versuchen.", "Échec de l'installation. Vérifiez le journal ci-dessus et réessayez.", "La instalación falló. Revisa el registro arriba e inténtalo de nuevo.", "Ошибка установки. Проверьте журнал выше и повторите попытку.", "Cài đặt thất bại. Hãy xem nhật ký ở trên và thử lại."),
    ("pi installed! Starting…", "pi 安装完成！正在启动…", "pi のインストールが完了しました！起動中…", "pi 설치 완료! 시작하는 중…", "pi installiert! Wird gestartet…", "pi installé ! Démarrage…", "¡pi instalado! Iniciando…", "pi установлен! Запуск…", "Đã cài xong pi! Đang khởi động…"),
    ("· installing pi…", "· 正在安装 pi…", "· pi をインストール中…", "· pi 설치 중…", "· installiere pi…", "· installation de pi…", "· instalando pi…", "· установка pi…", "· đang cài pi…"),
    ("· install failed", "· 安装失败", "· インストール失敗", "· 설치 실패", "· Installation fehlgeschlagen", "· échec de l'installation", "· error de instalación", "· ошибка установки", "· cài đặt thất bại"),
    ("Install Node.js", "安装 Node.js", "Node.js をインストール", "Node.js 설치", "Node.js installieren", "Installer Node.js", "Instalar Node.js", "Установить Node.js", "Cài đặt Node.js"),
    ("Node.js is not installed (required by pi). Click Install Node.js first.", "未检测到 Node.js（运行 pi 需要 Node.js 20+），请先点击「安装 Node.js」。", "Node.js が見つかりません（pi には Node.js 20+ が必要です）。先に「Node.js をインストール」を押してください。", "Node.js가 설치되어 있지 않습니다(pi 실행에 필요). 먼저 Node.js 설치를 누르세요.", "Node.js ist nicht installiert (für pi erforderlich). Klicken Sie zuerst auf Node.js installieren.", "Node.js n'est pas installé (requis par pi). Cliquez d'abord sur Installer Node.js.", "Node.js no está instalado (necesario para pi). Haz clic primero en Instalar Node.js.", "Node.js не установлен (требуется для pi). Сначала нажмите «Установить Node.js».", "Chưa cài đặt Node.js (cần cho pi). Hãy nhấn Cài đặt Node.js trước."),
    ("Installing Node.js… (see progress log above)", "正在安装 Node.js…（上方实时显示安装进度）", "Node.js をインストール中…（上に進捗ログを表示）", "Node.js 설치 중… (위 로그에서 진행 상황 확인)", "Node.js wird installiert… (Fortschritt oben im Protokoll)", "Installation de Node.js… (voir le journal ci-dessus)", "Instalando Node.js… (ver el registro arriba)", "Установка Node.js… (ход установки показан выше)", "Đang cài đặt Node.js… (xem tiến trình ở trên)"),
    ("· installing Node.js…", "· 正在安装 Node.js…", "· Node.js をインストール中…", "· Node.js 설치 중…", "· installiere Node.js…", "· installation de Node.js…", "· instalando Node.js…", "· установка Node.js…", "· đang cài Node.js…"),
    ("Node.js installed! Now click Install pi.", "Node.js 安装完成！现在请点击「安装 pi」。", "Node.js のインストールが完了しました！「pi をインストール」を押してください。", "Node.js 설치 완료! 이제 pi 설치를 누르세요.", "Node.js installiert! Klicken Sie jetzt auf pi installieren.", "Node.js installé ! Cliquez maintenant sur Installer pi.", "¡Node.js instalado! Ahora haz clic en Instalar pi.", "Node.js установлен! Теперь нажмите «Установить pi».", "Đã cài xong Node.js! Bây giờ hãy nhấn Cài đặt pi."),
    ("winget not found. Opened https://nodejs.org/ in your browser — install Node.js LTS, then restart piGui.", "未找到 winget，已在浏览器打开 https://nodejs.org/ —— 请下载安装 Node.js LTS 后重启 piGui。", "winget が見つかりません。ブラウザで https://nodejs.org/ を開きました。Node.js LTS をインストール後、piGui を再起動してください。", "winget을 찾을 수 없어 브라우저에서 https://nodejs.org/ 를 열었습니다. Node.js LTS 설치 후 piGui를 다시 실행하세요.", "winget nicht gefunden. https://nodejs.org/ wurde im Browser geöffnet — installieren Sie Node.js LTS und starten Sie piGui neu.", "winget introuvable. https://nodejs.org/ a été ouvert dans votre navigateur — installez Node.js LTS puis redémarrez piGui.", "No se encontró winget. Se abrió https://nodejs.org/ en tu navegador: instala Node.js LTS y reinicia piGui.", "winget не найден. В браузере открыта страница https://nodejs.org/ — установите Node.js LTS и перезапустите piGui.", "Không tìm thấy winget. Đã mở https://nodejs.org/ trong trình duyệt — hãy cài Node.js LTS rồi khởi động lại piGui."),
    ("Homebrew not found. Opened https://nodejs.org/ — install Node.js LTS, then restart piGui.", "未找到 Homebrew，已打开 https://nodejs.org/ —— 请安装 Node.js LTS 后重启 piGui。", "Homebrew が見つかりません。https://nodejs.org/ を開きました。Node.js LTS をインストール後、piGui を再起動してください。", "Homebrew를 찾을 수 없어 https://nodejs.org/ 를 열었습니다. Node.js LTS 설치 후 piGui를 다시 실행하세요.", "Homebrew nicht gefunden. https://nodejs.org/ wurde geöffnet — installieren Sie Node.js LTS und starten Sie piGui neu.", "Homebrew introuvable. https://nodejs.org/ a été ouvert — installez Node.js LTS puis redémarrez piGui.", "No se encontró Homebrew. Se abrió https://nodejs.org/: instala Node.js LTS y reinicia piGui.", "Homebrew не найден. Открыта страница https://nodejs.org/ — установите Node.js LTS и перезапустите piGui.", "Không tìm thấy Homebrew. Đã mở https://nodejs.org/ — hãy cài Node.js LTS rồi khởi động lại piGui."),
    ("pi installed successfully!", "pi 安装完成！", "pi のインストールが完了しました！", "pi 설치가 완료되었습니다!", "pi wurde erfolgreich installiert!", "pi a été installé avec succès !", "¡pi se instaló correctamente!", "pi успешно установлен!", "Đã cài đặt pi thành công!"),
    ("pi installed successfully! Starting pi…", "✓ pi 安装完成！正在启动 pi…", "✓ pi のインストールが完了しました！pi を起動しています…", "✓ pi 설치 완료! pi를 시작하는 중…", "✓ pi erfolgreich installiert! pi wird gestartet…", "✓ pi installé avec succès ! Démarrage de pi…", "✓ ¡pi instalado correctamente! Iniciando pi…", "✓ pi успешно установлен! Запуск pi…", "✓ Cài đặt pi thành công! Đang khởi động pi…"),
    ("pi installed successfully! Click the folder button (top-left) to open a project and start chatting.", "✓ pi 安装完成！点击左上角 📂 图标选择一个项目文件夹即可开始使用。", "✓ pi のインストールが完了しました！左上の 📂 ボタンからプロジェクトフォルダを選んで会話を始めてください。", "✓ pi 설치 완료! 왼쪽 위 📂 버튼을 눌러 프로젝트 폴더를 선택하면 바로 대화를 시작할 수 있습니다.", "✓ pi erfolgreich installiert! Klicken Sie oben links auf 📂, um einen Projektordner zu öffnen.", "✓ pi installé avec succès ! Cliquez sur 📂 en haut à gauche pour ouvrir un dossier de projet.", "✓ ¡pi instalado correctamente! Haz clic en 📂 arriba a la izquierda para abrir un proyecto.", "✓ pi успешно установлен! Нажмите 📂 вверху слева, чтобы выбрать папку проекта.", "✓ Cài đặt pi thành công! Nhấn nút 📂 ở góc trên bên trái để chọn thư mục dự án và bắt đầu."),
    ("C: drive has less than 4 GB free (%.1f GB available). Because Node.js and npm cache require substantial space, installing to %s instead.",
     "C 盘剩余空间不足 4 GB（当前可用 %.1f GB）。因 Node.js 及 npm 缓存后续占用空间较大，将自动安装到 %s。",
     "C ドライブの空き容量が 4 GB 未満です（残り %.1f GB）。Node.js と npm キャッシュは容量を多く使うため、代わりに %s へインストールします。",
     "C 드라이브 여유 공간이 4 GB 미만입니다(현재 %.1f GB). Node.js와 npm 캐시는 공간을 많이 차지하므로 대신 %s에 설치합니다.",
     "Auf Laufwerk C: sind weniger als 4 GB frei (%.1f GB verfügbar). Da Node.js und der npm-Cache viel Speicherplatz benötigen, wird stattdessen nach %s installiert.",
     "Le lecteur C: dispose de moins de 4 Go libres (%.1f Go disponibles). Node.js et le cache npm nécessitant beaucoup d'espace, l'installation se fera dans %s.",
     "La unidad C: tiene menos de 4 GB libres (%.1f GB disponibles). Como Node.js y la caché de npm ocupan bastante espacio, se instalará en %s.",
     "На диске C: меньше 4 ГБ свободного места (доступно %.1f ГБ). Поскольку Node.js и кэш npm требуют много места, установка пойдёт в %s.",
     "Ổ đĩa C: còn dưới 4 GB trống (còn %.1f GB). Vì Node.js và bộ nhớ đệm npm tốn nhiều dung lượng, sẽ tự động cài vào %s."),
    ("Installing Node.js to %s (C: drive has %.1f GB free).",
     "正在将 Node.js 安装到 %s（C 盘当前可用 %.1f GB）。",
     "Node.js を %s にインストールしています（C ドライブ残り %.1f GB）。",
     "Node.js를 %s에 설치하는 중입니다(C 드라이브 여유 %.1f GB).",
     "Node.js wird nach %s installiert (C: hat %.1f GB frei).",
     "Installation de Node.js dans %s (%.1f Go libres sur C:).",
     "Instalando Node.js en %s (C: tiene %.1f GB libres).",
     "Установка Node.js в %s (на диске C: свободно %.1f ГБ).",
     "Đang cài đặt Node.js vào %s (ổ C: còn %.1f GB trống)."),
    ("Node.js installed to %s! Now click Install pi.",
     "Node.js 已安装到 %s！现在请点击「安装 pi」。",
     "Node.js を %s にインストールしました！「pi をインストール」を押してください。",
     "Node.js가 %s에 설치되었습니다! 이제 pi 설치를 누르세요.",
     "Node.js wurde nach %s installiert! Klicken Sie jetzt auf pi installieren.",
     "Node.js installé dans %s ! Cliquez maintenant sur Installer pi.",
     "¡Node.js instalado en %s! Ahora haz clic en Instalar pi.",
     "Node.js установлен в %s! Теперь нажмите «Установить pi».",
     "Đã cài Node.js vào %s! Bây giờ hãy nhấn Cài đặt pi."),
    ("npm install failed. Falling back to the official pi installer (https://pi.dev/install.ps1)…",
     "npm 安装失败，正在自动切换为 pi 官方安装脚本（https://pi.dev/install.ps1）…",
     "npm でのインストールに失敗しました。pi 公式インストーラー（https://pi.dev/install.ps1）に切り替えます…",
     "npm 설치에 실패하여 pi 공식 설치 스크립트(https://pi.dev/install.ps1)로 전환합니다…",
     "npm-Installation fehlgeschlagen. Wechsel zum offiziellen pi-Installer (https://pi.dev/install.ps1)…",
     "Échec de npm. Bascule vers l'installateur officiel de pi (https://pi.dev/install.ps1)…",
     "Falló la instalación por npm. Cambiando al instalador oficial de pi (https://pi.dev/install.ps1)…",
     "Ошибка установки через npm. Переключение на официальный установщик pi (https://pi.dev/install.ps1)…",
     "Cài qua npm thất bại. Đang chuyển sang trình cài đặt chính thức của pi (https://pi.dev/install.ps1)…"),
    ("npm failed — trying official pi installer…",
     "npm 安装失败，正在尝试 pi 官方安装脚本…",
     "npm 失敗 — pi 公式インストーラーを試行中…",
     "npm 실패 — pi 공식 설치 스크립트 시도 중…",
     "npm fehlgeschlagen — offizieller pi-Installer läuft…",
     "npm a échoué — essai de l'installateur officiel…",
     "npm falló — probando el instalador oficial de pi…",
     "npm не сработал — запуск официального установщика pi…",
     "npm thất bại — đang thử trình cài đặt chính thức của pi…"),
    ("No AI models configured",
     "未检测到模型配置",
     "AI モデルが未設定です",
     "AI 모델이 설정되지 않음",
     "Keine KI-Modelle konfiguriert",
     "Aucun modèle IA configuré",
     "Sin modelos de IA configurados",
     "Модели ИИ не настроены",
     "Chưa cấu hình mô hình AI"),
    ("No AI models configured in pi. Local inference engine Strata: https://stratallm.org",
     "未获取到 pi 的模型配置。本地推理引擎 Strata 官网：https://stratallm.org",
     "pi にモデル設定が見つかりません。ローカル推論エンジン Strata: https://stratallm.org",
     "pi에 모델 설정이 없습니다. 로컬 추론 엔진 Strata: https://stratallm.org",
     "Keine Modelle in pi konfiguriert. Lokale Inferenz-Engine Strata: https://stratallm.org",
     "Aucun modèle configuré dans pi. Moteur d'inférence local Strata : https://stratallm.org",
     "No hay modelos configurados en pi. Motor de inferencia local Strata: https://stratallm.org",
     "В pi не настроены модели. Локальный движок инференса Strata: https://stratallm.org",
     "Chưa cấu hình mô hình trong pi. Công cụ suy luận cục bộ Strata: https://stratallm.org"),
    ("No model configuration was found in pi.\nWould you like to use the local inference engine Strata?\nOfficial website: https://stratallm.org\n\nChoose \"Use Strata\" to open Strata's website, or \"Configure pi\" to launch the pi console for model setup.",
     "未获取到 pi 的模型配置。\n是否需要使用本地推理引擎 Strata？\n官方网址：https://stratallm.org\n\n点击「使用 Strata」打开 Strata 官网，或点击「配置 pi」启动控制台进行 pi 模型配置。",
     "pi のモデル設定が見つかりませんでした。\nローカル推論エンジン Strata を使用しますか？\n公式サイト: https://stratallm.org\n\n「Strata を使う」で公式サイトを開き、「pi を設定」で pi の設定コンソールを起動します。",
     "pi의 모델 설정을 찾을 수 없습니다.\n로컬 추론 엔진 Strata를 사용하시겠습니까?\n공식 웹사이트: https://stratallm.org\n\n\"Strata 사용\"을 누르면 Strata 웹사이트가 열리고, \"pi 설정\"을 누르면 pi 모델 설정 콘솔이 실행됩니다.",
     "In pi wurde keine Modellkonfiguration gefunden.\nMöchten Sie die lokale Inferenz-Engine Strata verwenden?\nOffizielle Website: https://stratallm.org\n\nWählen Sie „Strata nutzen“ für die Website oder „pi einrichten“ für die pi-Konsole.",
     "Aucune configuration de modèle trouvée dans pi.\nSouhaitez-vous utiliser le moteur d'inférence local Strata ?\nSite officiel : https://stratallm.org\n\nChoisissez « Utiliser Strata » pour ouvrir le site, ou « Configurer pi » pour lancer la console pi.",
     "No se encontró configuración de modelos en pi.\n¿Deseas usar el motor de inferencia local Strata?\nSitio oficial: https://stratallm.org\n\nElige \"Usar Strata\" para abrir su sitio web, o \"Configurar pi\" para abrir la consola de pi.",
     "Конфигурация моделей в pi не найдена.\nХотите использовать локальный движок инференса Strata?\nОфициальный сайт: https://stratallm.org\n\nНажмите «Использовать Strata», чтобы открыть сайт, или «Настроить pi», чтобы открыть консоль настройки pi.",
     "Không tìm thấy cấu hình mô hình trong pi.\nBạn có muốn dùng công cụ suy luận cục bộ Strata không?\nTrang chính thức: https://stratallm.org\n\nChọn \"Dùng Strata\" để mở trang web, hoặc \"Cấu hình pi\" để mở cửa sổ dòng lệnh cấu hình pi."),
    ("Use Strata",
     "使用 Strata",
     "Strata を使う",
     "Strata 사용",
     "Strata nutzen",
     "Utiliser Strata",
     "Usar Strata",
     "Strata",
     "Dùng Strata"),
    ("Configure pi",
     "配置 pi",
     "pi を設定",
     "pi 설정",
     "pi einrichten",
     "Configurer pi",
     "Configurar pi",
     "Настроить pi",
     "Cấu hình pi"),
    ("Opened Strata official website: https://stratallm.org (GitHub: https://github.com/Niko1221/Strata)",
     "已打开 Strata 官网：https://stratallm.org（GitHub：https://github.com/Niko1221/Strata）",
     "Strata 公式サイトを開きました: https://stratallm.org (GitHub: https://github.com/Niko1221/Strata)",
     "Strata 공식 웹사이트를 열었습니다: https://stratallm.org (GitHub: https://github.com/Niko1221/Strata)",
     "Offizielle Strata-Website geöffnet: https://stratallm.org (GitHub: https://github.com/Niko1221/Strata)",
     "Site officiel de Strata ouvert : https://stratallm.org (GitHub : https://github.com/Niko1221/Strata)",
     "Sitio oficial de Strata abierto: https://stratallm.org (GitHub: https://github.com/Niko1221/Strata)",
     "Открыт официальный сайт Strata: https://stratallm.org (GitHub: https://github.com/Niko1221/Strata)",
     "Đã mở trang chính thức Strata: https://stratallm.org (GitHub: https://github.com/Niko1221/Strata)"),
    ("Opened https://stratallm.org",
     "已打开 https://stratallm.org",
     "https://stratallm.org を開きました",
     "https://stratallm.org 열림",
     "https://stratallm.org geöffnet",
     "https://stratallm.org ouvert",
     "Abierto https://stratallm.org",
     "Открыт https://stratallm.org",
     "Đã mở https://stratallm.org"),
    ("Opened pi configuration console",
     "已打开 pi 配置控制台",
     "pi 設定コンソールを開きました",
     "pi 설정 콘솔을 열었습니다",
     "pi-Konfigurationskonsole geöffnet",
     "Console de configuration pi ouverte",
     "Consola de configuración de pi abierta",
     "Открыта консоль настройки pi",
     "Đã mở cửa sổ cấu hình pi"),
    ("Opened pi configuration console. After configuring your model / API key (e.g. /login), click Refresh or reopen your project.",
     "已启动 pi 配置控制台。在控制台中完成模型 / API Key 配置（如输入 /login）后，点击刷新或重新打开项目即可。",
     "pi 設定コンソールを起動しました。モデルや API キーを設定（例: /login）した後、更新を押すかプロジェクトを開き直してください。",
     "pi 설정 콘솔을 열었습니다. 모델 / API 키를 설정(예: /login)한 뒤 새로고침하거나 프로젝트를 다시 여세요.",
     "pi-Konfigurationskonsole gestartet. Nach der Einrichtung von Modell / API-Schlüssel (z. B. /login) bitte aktualisieren oder Projekt neu öffnen.",
     "Console de configuration pi ouverte. Après avoir configuré votre modèle / clé API (ex. /login), cliquez sur Actualiser ou rouvrez le projet.",
     "Consola de configuración de pi abierta. Tras configurar tu modelo o clave API (p. ej. /login), pulsa Actualizar o vuelve a abrir el proyecto.",
     "Консоль настройки pi запущена. После настройки модели / API-ключа (например, /login) нажмите «Обновить» или откройте проект заново.",
     "Đã mở cửa sổ cấu hình pi. Sau khi thiết lập mô hình / API key (ví dụ /login), hãy nhấn Làm mới hoặc mở lại dự án."),
    ("Failed to open the pi configuration console.",
     "无法启动 pi 配置控制台。",
     "pi 設定コンソールを起動できませんでした。",
     "pi 설정 콘솔을 열지 못했습니다.",
     "pi-Konfigurationskonsole konnte nicht geöffnet werden.",
     "Impossible d'ouvrir la console de configuration pi.",
     "No se pudo abrir la consola de configuración de pi.",
     "Не удалось открыть консоль настройки pi.",
     "Không thể mở cửa sổ cấu hình pi."),
    ("Contact: WeChat masterlivens  ·  Email masterlivens@gmail.com",
     "联系方式：微信 masterlivens  ·  邮箱 masterlivens@gmail.com",
     "連絡先：WeChat masterlivens  ·  メール masterlivens@gmail.com",
     "연락처: WeChat masterlivens  ·  이메일 masterlivens@gmail.com",
     "Kontakt: WeChat masterlivens  ·  E-Mail masterlivens@gmail.com",
     "Contact : WeChat masterlivens  ·  E-mail masterlivens@gmail.com",
     "Contacto: WeChat masterlivens  ·  Correo masterlivens@gmail.com",
     "Контакты: WeChat masterlivens  ·  Email masterlivens@gmail.com",
     "Liên hệ: WeChat masterlivens  ·  Email masterlivens@gmail.com"),
    ("Working",
     "处理中",
     "処理中",
     "작업 중",
     "Wird ausgeführt",
     "En cours",
     "Trabajando",
     "Выполняется",
     "Đang xử lý"),
    ("Process",
     "思考与工具过程",
     "思考とツール処理",
     "사고 및 도구 과정",
     "Denk- & Werkzeugschritte",
     "Réflexion et outils",
     "Pensamiento y herramientas",
     "Размышление и инструменты",
     "Quá trình suy nghĩ & công cụ"),
    ("%d thinking · %d tool calls",
     "%d 次思考 · %d 次工具调用",
     "思考 %d 回 · ツール %d 回",
     "사고 %d회 · 도구 %d회",
     "%d Denkschritte · %d Werkzeugaufrufe",
     "%d réflexions · %d appels d'outils",
     "%d pensamientos · %d llamadas de herramientas",
     "размышлений: %d · инструментов: %d",
     "%d lần suy nghĩ · %d lần gọi công cụ"),
    ("%d thinking",
     "%d 次思考",
     "思考 %d 回",
     "사고 %d회",
     "%d Denkschritte",
     "%d réflexions",
     "%d pensamientos",
     "размышлений: %d",
     "%d lần suy nghĩ"),
    ("%d tool calls",
     "%d 次工具调用",
     "ツール %d 回",
     "도구 %d회",
     "%d Werkzeugaufrufe",
     "%d appels d'outils",
     "%d llamadas de herramientas",
     "инструментов: %d",
     "%d lần gọi công cụ"),
    ("Waiting for model response…",
     "正在等待模型响应…",
     "モデルの応答を待っています…",
     "모델 응답 대기 중…",
     "Warte auf Modellantwort…",
     "En attente de la réponse du modèle…",
     "Esperando respuesta del modelo…",
     "Ожидание ответа модели…",
     "Đang chờ mô hình phản hồi…"),
    ("waiting",
     "等待响应",
     "応答待ち",
     "대기 중",
     "wartet",
     "en attente",
     "esperando",
     "ожидание",
     "đang chờ"),
    ("thinking",
     "思考中",
     "思考中",
     "생각 중",
     "denkt",
     "réflexion",
     "pensando",
     "размышляет",
     "đang suy nghĩ"),
    ("running tool",
     "执行工具",
     "ツール実行中",
     "도구 실행 중",
     "Werkzeug läuft",
     "outil en cours",
     "ejecutando herramienta",
     "выполняется инструмент",
     "đang chạy công cụ"),
    ("writing",
     "生成中",
     "生成中",
     "작성 중",
     "schreibt",
     "génération",
     "escribiendo",
     "генерация",
     "đang viết"),
    ("Rendering: GPU (compiled into libawtk; this build has no software fallback).",
     "渲染：GPU（已编入 libawtk，当前构建不含软件渲染回退）。",
     "描画: GPU（libawtk に組み込み済み。このビルドにソフトウェアフォールバックはありません）。",
     "렌더링: GPU(libawtk에 내장됨; 이 빌드에는 소프트웨어 폴백이 없습니다).",
     "Rendering: GPU (in libawtk integriert; dieser Build hat keinen Software-Fallback).",
     "Rendu : GPU (intégré à libawtk ; cette version n'a pas de repli logiciel).",
     "Renderizado: GPU (compilado en libawtk; esta compilación no tiene modo software).",
     "Рендеринг: GPU (встроен в libawtk; в этой сборке нет программного рендеринга).",
     "Kết xuất: GPU (tích hợp trong libawtk; bản dựng này không có chế độ phần mềm)."),
    ("Rendering: GPU (compiled into libawtk), but this machine cannot create an OpenGL context.",
     "渲染：GPU（已编入 libawtk），但本机无法创建 OpenGL 上下文。",
     "描画: GPU（libawtk に組み込み済み）ですが、この環境では OpenGL コンテキストを作成できません。",
     "렌더링: GPU(libawtk에 내장됨)이지만 이 시스템에서 OpenGL 컨텍스트를 만들 수 없습니다.",
     "Rendering: GPU (in libawtk integriert), aber auf diesem System kann kein OpenGL-Kontext erstellt werden.",
     "Rendu : GPU (intégré à libawtk), mais cette machine ne peut pas créer de contexte OpenGL.",
     "Renderizado: GPU (compilado en libawtk), pero este equipo no puede crear un contexto OpenGL.",
     "Рендеринг: GPU (встроен в libawtk), но на этой машине не удаётся создать контекст OpenGL.",
     "Kết xuất: GPU (tích hợp trong libawtk), nhưng máy này không thể tạo ngữ cảnh OpenGL."),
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
        # 相邻字面量在 C 里会拼成一个（clang-format 把长文案折行后还是一个 key），
        # 挨着的一串要拼起来算一个 key，不然折了行的长文案会被当成两个缺 key。
        chunk = re.compile(r'(?:"(?:[^"\\]|\\.)*"[\s]*)+')
        for m in chunk.finditer(src[j + 3 : k - 1]):
            parts = [cstr(x) for x in lit.findall(m.group(0))]
            if parts:
                out.append("".join(parts))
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
