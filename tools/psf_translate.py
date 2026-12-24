#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""psf_translate.py — экстрактор/инжектор текста для перевода скриптов PSF.

Движок FGOS (Sadistic Medicine, 1998): .psf = CP932-текст, каждый байт
XOR 0xFF (дизасм 0x406AC8 `not dl`). Правила токенизатора (0x406BF0):

  - строка с CP932 lead-байтом (>=0x81, не halfwidth) или '&' — ТЕКСТ;
  - '/' — комментарий разработчика: движок НЕ показывает его никогда
    (метки сцен «/Ｓ１〈倉庫〉», заметки «/■Ｓ１Ａ へ», описания CG
    «/●…»). В перевод не попадает — идёт в файл перевода строками
    контекста '# …', чтобы переводчик видел сцену;
  - ':' — метка и команды движка (TL/CDS/GO/…): в файл перевода НЕ
    пишутся вовсе (игрок их не видит, для перевода это шум);
  - иначе первое слово матчится с 25 токенами (регистрозависимо!);
    несовпало — движок молча пропускает строку (мёртвые опечатки
    оригинала вроде 'Gl 210 0' / 'Tl' / 'TH続き…' — тоже сюда).

Куда идёт переводимый текст:
  - нарративные строки (текст между TL/TP/TH);
  - `CS вопрос 《вар1》 《вар2》` — вопрос и 2 варианта на одной строке;
    переносить 《》 в перевод нужно (движок парсит по этим скобкам,
    формат '%s %s %s %s' @0x4058e0);
  - `&姓&`/`&名&` в тексте — маркеры имени игрока, сохранять как есть.

Формат файла перевода (одна запись на блок):

  > ОРИГИНАЛ (может быть многострочным: >> продолжение)
  < ПЕРЕВОД (<< продолжение; пусто = не переведено, оригинал остаётся)

  @@ file.psf           — заголовок секции файла
  # [N] /комментарий    — контекст из оригинала (строка N): ТОЛЬКО
                          комментарии разработчика (заголовки сцен,
                          описания CG), движок их не показывает; НЕ
                          переводить и не удалять. Команды движка
                          (TL/CDS/GO/…) в файл не пишутся вовсе.
  !!file.psf:СТРОКА     — маркер позиции блока (не трогать при
                          редактировании: инструмент по нему проверяет,
                          что оригиналы не разъехались)

Поддержка русского: '--enc utf8' пишет весь файл в UTF-8 с BOM —
движок-порт детектит BOM и декодирует весь файл как UTF-8 (можно
смешивать японский и любой язык). В оригинальный Fgos.exe русский
вставить нельзя (там только CP932).

Команды:
  extract <вход...> <out>  — вытащить текст. Вход: один или несколько
        .psf-файлов И/ИЛИ каталогов (каталог = все .psf из него).
        Выход: файл .txt — всё в один файл (секции @@ на скрипт), или
        КАТАЛОГ — по одному .txt на каждый .psf с текстом, имена те же
        (S1.psf -> S1.txt; существующий путь-каталог определяется по
        факту, несуществующий без .txt считается каталогом). Файлы,
        где уже есть переводы, НЕ перезаписываются (--force — силой).
        Примеры: extract script/S1.psf script/S2.psf s12.txt
                 extract script/ txt_out/
  rebuild <script_dir> <trans> <out_dir> [--enc ...]
        — собрать переведённые .psf. trans: файл .txt ИЛИ каталог
          .txt-файлов (секции @@ сливаются). На выходе — ПОЛНЫЙ каталог:
          упомянутые в переводе .psf репакятся, остальные (безтекстовые
          роутеры — start.psf и ещё 35) копируются байт-в-байт; out_dir
          можно класть в gamedir целиком (раньше писались
          только упомянутые — 288 из 334, и движок падал на
          'jump_file: not found: start').
          «Голый» txt без @@/!! (сторонний переводчик, > / >> / < / <<)
          тоже принимается: блоки относятся к <имя_txt>.psf и ищутся
          в .psf ПО ТЕКСТУ оригинала.
  check <script_dir> <trans>  — проверить целостность (файл или каталог)
  stats <trans>               — прогресс перевода (файл или каталог)

Байт-точность: rebuild с пустыми переводами воспроизводит оригинал
побайтно (проверено на всех 334 скриптах Sadistic Medicine).
"""
import argparse
import os
import re
import shutil
import sys
import glob

# ---------------------------------------------------------------- codec ---

def psf_decode_bytes(raw: bytes) -> bytes:
    return bytes(b ^ 0xFF for b in raw)

def psf_encode_bytes(txt: bytes) -> bytes:
    return bytes(b ^ 0xFF for b in txt)


# ----------------------------------------------------- язык (по движку) ---

# 25 живых токенов (FORMATS.md §3.2, таблица 0x420870) + мёртвые,
# которые движок пропускает (неизвестная команда = no-op 0x406B80).
LIVE_TOKENS = {
    'TO', 'TC', 'TH', 'END', ':', 'JP', 'IF', 'WM', '#G', 'GL', 'GI',
    'CDP', 'CDS', 'WVP', 'WVS', 'JF', 'GO', 'AW', 'TL', 'TP', 'CS',
    'FC', 'RM', 'MVP', '$',
}
DEAD_TOKENS = {'RL', 'CO', 'WPS', 'TTL', 'FLOG', 'ENDING_FLOG', 'CAL'}


def classify(line: str):
    """Классификация строки скрипта по правилам токенизатора 0x406BF0.

    Возвращает (kind, rest):
      kind: 'text'      — нарратив (CP932 lead / halfwidth kana / '&')
             'cs'        — развилка CS (аргументы = вопрос + варианты)
             'comment'   — строка '/...' (заголовок сцены, не выводится)
             'label'     — ':name'
             'command'   — живая команда
             'unknown'   — несовпало ни с чем (движок пропускает:
                           сюда попадают мёртвые команды и опечатки
                           вроде 'Gl 210 0' / 'Tl' из оригинала)
    """
    if not line:
        return 'empty', line
    b0 = ord(line[0])
    if line.startswith('/'):
        return 'comment', line[1:]
    if line.startswith(':'):
        return 'label', line[1:]
    if line.startswith('&'):
        return 'text', line
    if b0 >= 0x80:
        # CP932 lead/trail проверяется в байтах; в str достаточно >=0x80:
        # halfwidth kana (0xA1-0xDF) и все lead-байты (0x81-0x9F, 0xE0-0xEF)
        # дают ord >= 0x81, а ASCII уже отсечён. Тонкость: 0x80 не бывает.
        return 'text', line
    # первое слово — кандидат в команды
    word = line.split(' ')[0].split('\u3000')[0]
    if word.startswith('$'):
        return 'command', line            # присваивание $X = V
    if word in ('IF',):                   # IF $X = V :label — тоже команда
        return 'command', line
    if word in LIVE_TOKENS or word in DEAD_TOKENS:
        # CS несёт переводимый текст; TH с приклеенным текстом
        # (напр. 'TH・・・どういうことだ？') движок трактует как команду TH,
        # хвост строки игнорируется — поэтому НЕ текст, а команда.
        return ('cs' if word == 'CS' else 'command'), line
    return 'unknown', line


def split_cs(line: str):
    """CS вопрос 《в1》 《в2》 -> (prefix='CS ', вопрос, [в1, в2], суффикс).

    Движок парсит sscanf '%s %s %s %s': первый токен = CS, дальше
    пробельные куски. Варианты всегда в 《...》. Ведущие полноширинные
    пробелы и паддинг внутри скобок — часть авторского оформления,
    переводчик может их менять; мы сохраняем структуру «CS q 《a》 《b》».
    """
    m = re.match(r'^(CS\s+)(.*?)(\s*)(《[^》]*》)(\s*)(《[^》]*》)(\s*)$',
                 line, re.S)
    if not m:
        return None
    q = m.group(2)
    # вопрос может быть пустым (только варианты)
    return m.group(1), q, [m.group(4), m.group(6)], m.group(7)


# ------------------------------------------------------ парсинг PSF-файла ---

class Entry:
    """Переводимая единица: 1+ строк одного типа."""
    __slots__ = ('kind', 'lines', 'line_no')

    def __init__(self, kind, lines, line_no):
        self.kind = kind          # 'text' | 'cs' | 'comment' | 'command'
        self.lines = lines        # исходные строки (без CRLF)
        self.line_no = line_no    # номер первой строки в файле (1-based)


def parse_psf(path):
    """-> (list[Entry], raw_bytes, text, had_final_nl).

    'text'/'cs' — переводимые блоки (то, что движок показывает игроку);
    'comment'/'command' — только контекст для переводчика.
    """
    raw = open(path, 'rb').read()
    txt = psf_decode_bytes(raw).decode('cp932')
    # движок режет по CRLF; хвостовой перевод сохраняем отдельно
    had_final_nl = txt.endswith('\r\n')
    lines = txt.split('\r\n')
    if had_final_nl:
        lines = lines[:-1]
    entries = []
    i = 0
    while i < len(lines):
        ln = lines[i]
        if not ln.strip():
            i += 1
            continue
        kind, _ = classify(ln)
        if kind == 'text':
            # смежные текст-строки — один блок (движок копит их до TL/TP)
            block = [ln]
            i += 1
            while i < len(lines):
                k2, _ = classify(lines[i])
                if k2 == 'text' and lines[i].strip():
                    block.append(lines[i])
                    i += 1
                else:
                    break
            entries.append(Entry('text', block, i - len(block) + 1))
        else:
            # комментарий/команда/метка/неизвестное — одна контекстная
            # строка; помечаем только то, что полезно видеть переводчику
            entries.append(Entry(kind, [ln], i + 1))
            i += 1
    return entries, raw, txt, had_final_nl


# ------------------------------------------------------------- extract ----

def gather_psf(inputs):
    """Входы (файлы и/или каталоги) -> отсортированный список .psf путей.

    Ошибка, если файл не .psf или каталог пуст; дубликаты убираются.
    """
    out = []
    for x in inputs:
        if os.path.isdir(x):
            found = sorted(glob.glob(os.path.join(x, '*.psf')))
            if not found:
                sys.exit(f'нет .psf в каталоге {x}')
            out.extend(found)
        elif os.path.isfile(x):
            if not x.lower().endswith('.psf'):
                sys.exit(f'{x}: не .psf-файл (extract берёт только скрипты)')
            out.append(x)
        else:
            sys.exit(f'{x}: не найден')
    # детерминированный порядок без дубликатов (по имени; каталог
    # скриптов плоский, коллизий имён быть не может)
    return sorted(set(out), key=os.path.basename)


# В файл перевода строками контекста '# [N] …' идут ТОЛЬКО
# комментарии разработчика ('/'-строки: заголовки сцен «/Ｓ１〈倉庫〉»,
# заметки «/■Ｓ１Ａ へ», описания CG «/●…») — движок их не показывает,
# но переводчику они дают сцену. Команды движка (TL/CDS/GO/…), метки и
# unknown-строки в файл НЕ пишутся вовсе: игрок их не видит, для
# перевода это шум (22828 строк шума против 3284 полезных — убрано
# по просьбе пользователя).
CONTEXT_KINDS = {'comment'}


def _trans_file_header():
    return ('# FGOS translation file (Sadistic Medicine)\n'
            '# > оригинал (>> продолжение) / < перевод (<< продолжение)\n'
            '# Пустая строка после < = не переведено, оригинал остаётся.\n'
            '# Строки "# [N] …" — контекст: комментарии разработчика\n'
            '# (заголовки сцен), игрок их НЕ видит — не переводить.\n'
            '# Русский: rebuild --enc utf8 (UTF-8 c BOM, движок-порт);\n'
            '# оригинальный exe понимает только CP932.\n'
            '# Сохраняйте &姓&/&名& и 《》 у вариантов CS.\n\n')


def _write_section(f, name, entries):
    """Секция одного .psf в файл перевода -> (блоков, строк контекста).

    'text'/'cs' — переводимые блоки; 'comment' — контекст '# [N]';
    command/label/unknown не пишутся вовсе (игрок их не видит).
    """
    n_entries = n_context = 0
    f.write(f'@@ {name}\n')
    for e in entries:
        if e.kind in CONTEXT_KINDS:
            f.write(f'# [{e.line_no}] {e.lines[0]}\n')
            n_context += 1
        elif e.kind in ('text', 'cs'):
            f.write(f'!!{name}:{e.line_no}\n')
            for j, ln in enumerate(e.lines):
                f.write(('>' if j == 0 else '>>') + ln + '\n')
            f.write('<\n\n')          # пустой перевод по умолчанию
            n_entries += 1
    f.write('\n')
    return n_entries, n_context


def _has_any_translation(trans):
    for entries in trans.values():
        for _ln, _o, tr in entries:
            if any(s.strip() for s in tr):
                return True
    return False


def _safe_parse_translation(path):
    """parse_translation, не падающий на битом файле (для проверок)."""
    try:
        return parse_translation(path)[0]
    except RebuildError:
        return {}


def _has_translatable(entries):
    return any(e.kind in ('text', 'cs') for e in entries)


def extract(inputs, out_path, force=False):
    """Вытащить текст в файл перевода.

    out_path — файл .txt (всё в один, секции @@) или КАТАЛОГ (по одному
    .txt на каждый .psf с текстом, имя то же: S1.psf -> S1.txt). Уже
    переведённые .txt не перезаписываются (force=True — перезаписать).
    """
    files = gather_psf(inputs)
    # выход-каталог: существует ИЛИ не заканчивается на .txt (mkdir)
    split = os.path.isdir(out_path) or not out_path.lower().endswith('.txt')
    n_entries = n_context = n_written = n_no_text = n_protected = 0
    header = _trans_file_header()

    if split:
        os.makedirs(out_path, exist_ok=True)
        for p in files:
            name = os.path.basename(p)
            entries, raw, _, _ = parse_psf(p)
            if not _has_translatable(entries):
                n_no_text += 1
                continue
            txt = os.path.join(out_path,
                               os.path.splitext(name)[0] + '.txt')
            # защита: файл с переводами не трогаем; проверка ДО открытия
            if not force and os.path.isfile(txt) and \
                    _has_any_translation(_safe_parse_translation(txt)):
                print(f'  ! {os.path.basename(txt)}: уже есть переводы — '
                      f'не трогаю (--force — перезаписать)', file=sys.stderr)
                n_protected += 1
                continue
            with open(txt, 'w', encoding='utf-8', newline='\n') as sink:
                sink.write(header)
                a, b = _write_section(sink, name, entries)
            n_entries += a
            n_context += b
            n_written += 1
        print(f'extract: {len(files)} файлов -> {out_path}/: '
              f'{n_written} .txt ({n_no_text} без текста пропущено'
              + (f', {n_protected} с переводами не тронуто'
                 if n_protected else '')
              + f'), {n_entries} блоков, {n_context} строк контекста')
    else:
        # один общий файл: перезапись снесла бы ВСЕ переводы — стоп-кран
        if not force and os.path.isfile(out_path) and \
                _has_any_translation(_safe_parse_translation(out_path)):
            sys.exit(f'{out_path}: уже есть переводы — extract перезапишет '
                     f'их; добавьте --force, если точно')
        with open(out_path, 'w', encoding='utf-8', newline='\n') as sink:
            sink.write(header)
            for p in files:
                name = os.path.basename(p)
                entries, raw, _, _ = parse_psf(p)
                if not _has_translatable(entries):
                    n_no_text += 1
                    continue
                a, b = _write_section(sink, name, entries)
                n_entries += a
                n_context += b
                n_written += 1
        print(f'extract: {len(files)} файлов ({n_written} с текстом, '
              f'{n_no_text} без текста пропущено), {n_entries} блоков, '
              f'{n_context} строк контекста -> {out_path}')
    return n_entries


# ------------------------------------------------------------- rebuild ----

class RebuildError(Exception):
    pass


def parse_translation(path):
    """Файл перевода -> {имя_файла: [(line_no, orig, trans), ...]}.

    Строки перевода возвращаются С НОВОЙ КОДИРОВКОЙ (str); пустой список
    = «не переведено».

    «Голый» формат: txt БЕЗ шапки/@@/!!-маркеров — только
    > / >> / < / << (так отдаёт сторонний переводчик). Блоки относятся
    к файлу <имя_txt>.psf (S50.txt -> S50.psf) и получают line_no=None
    — rebuild ищет их в .psf по тексту оригинала. Граница блока в
    таком файле — одиночный '>' после строк перевода.
    """
    cur_file = None
    cur_line_no = None
    orig = []
    trans = []
    result = {}
    order = []
    stem_psf = os.path.splitext(os.path.basename(path))[0] + '.psf'

    def flush_entry():
        nonlocal cur_file, orig, trans
        if not orig:
            # ни > ни >> не было — фиксировать нечего (шапка, контекст,
            # «мусорный» < без оригинала)
            orig, trans = [], []
            return
        if cur_file is None:
            cur_file = stem_psf
            if cur_file not in result:
                order.append(cur_file)
        result.setdefault(cur_file, []).append(
            (cur_line_no, orig, trans))
        orig, trans = [], []

    # utf-8-sig: файл перевода с BOM (utf8-выгрузка движка-порта и
    # редакторов типа Notepad) читается без \ufeff в 1-й строке;
    # без BOM кодировка та же (BOM ломал строку без префикса)
    for lineno, raw in enumerate(
            open(path, encoding='utf-8-sig').read().split('\n'), 1):
        if raw.startswith('@@ '):
            flush_entry()
            cur_file = raw[3:].strip()
            if cur_file not in result:
                result[cur_file] = []
                order.append(cur_file)
            cur_line_no = None
        elif raw.startswith('!!') and re.match(r'^!![^:]+:\d+$', raw):
            flush_entry()
            m = re.match(r'^!!([^:]+):(\d+)$', raw)
            cur_file = m.group(1)
            cur_line_no = int(m.group(2))
        elif raw.startswith('>>'):
            orig.append(raw[2:])
        elif raw.startswith('>'):
            if orig:
                # одиночный '>' после строк оригинала — граница блока
                # («голый» формат: за '>'…'<' сразу следует новый '>')
                flush_entry()
            # '>' или '>текст'
            orig.append(raw[1:])
        elif raw.startswith('<<'):
            trans.append(raw[2:])
        elif raw.startswith('<'):
            trans.append(raw[1:])
        elif raw.startswith('#'):
            continue
        elif raw.strip() == '':
            continue
        else:
            raise RebuildError(
                f'{path}:{lineno}: строка без префикса: {raw[:60]!r}')
    flush_entry()
    return result, order



def load_translations(trans_path):
    """Файл перевода ИЛИ каталог .txt -> ({имя: [(line_no, orig, trans)]}, порядок).

    Каталог — это результат `extract <вход> каталог/` (по одному .txt на
    .psf); секции @@ из всех файлов сливаются, одна и та же секция в
    двух файлах — ошибка.
    """
    if not os.path.isdir(trans_path):
        return parse_translation(trans_path)
    txts = sorted(glob.glob(os.path.join(trans_path, '*.txt')))
    if not txts:
        sys.exit(f'нет .txt в каталоге {trans_path}')
    merged = {}
    order = []
    seen_in = {}
    for t in txts:
        result, _ord = parse_translation(t)
        for name, entries in result.items():
            if name in seen_in:
                raise RebuildError(
                    f'секция @@ {name} в двух файлах каталога: '
                    f'{seen_in[name]} и {os.path.basename(t)}')
            seen_in[name] = os.path.basename(t)
            if name not in merged:
                merged[name] = []
                order.append(name)
            merged[name].extend(entries)
    return merged, order


def check_indent(orig, tr, where):
    """Латинский перевод без полноширинного отступа движок примет за
    команду (первый байт ASCII) — предупреждаем, не блокируем."""
    for ln in tr:
        if not ln.strip():
            continue
        if ln[0] < '\u0080' and not ln.startswith('&'):
            print(f'  ВНИМАНИЕ {where}: перевод начинается с ASCII '
                  f'({ln[:30]!r}) — движок сочтёт строку командой. '
                  f'Добавьте полноширинный пробел \u3000 в начало.',
                  file=sys.stderr)

def encode_line(line, enc):
    """Строка перевода -> байты в выбранной кодировке; с понятной ошибкой.

    utf8 = весь файл в UTF-8 с BOM (движок-порт детектит BOM и декодирует
    весь файл как UTF-8; можно смешивать японский и любой язык).
    """
    if enc == 'utf8':
        return line.encode('utf-8')
    try:
        return line.encode(enc)
    except UnicodeEncodeError as e:
        bad = line[max(0, e.start - 10):e.start + 10]
        raise RebuildError(
            f'символ {e.object[e.start:e.end]!r} не кодируется в {enc} '
            f'(контекст …{bad}…). Используйте --enc utf8: тогда весь файл '
            f'пишется в UTF-8 с BOM и смешивать языки можно свободно '
            f'(движок-порт понимает; оригинальный exe — только CP932).')


def rebuild(script_dir, trans_path, out_dir, enc, all_files=False):
    """out_dir — ПОЛНЫЙ каталог .psf.

    Упомянутые в переводе файлы репакятся с переводом; остальные .psf
    каталога (безтекстовые роутеры: start.psf, C1.psf и ещё 34)
    копируются байт-в-байт — раньше писались только упомянутые (288 из
    334), и движок падал 'jump_file: not found: start'. Блоки без
    !!-маркера («голый» формат) применяются по тексту оригинала.
    all_files — устаревший флаг, оставлен для совместимости вызовов.
    """
    trans, _order = load_translations(trans_path)
    os.makedirs(out_dir, exist_ok=True)
    files = sorted(glob.glob(os.path.join(script_dir, '*.psf')))
    if not files:
        sys.exit(f'нет .psf в {script_dir}')
    have = {os.path.basename(p) for p in files}
    for name in trans:
        if name not in have:
            print(f'  ВНИМАНИЕ: {name} из файла перевода не найден '
                  f'в {script_dir} — пропущен', file=sys.stderr)
    n_repl = n_same = byte_exact = n_copied = 0
    n_bare = n_bare_miss = 0
    for p in files:
        name = os.path.basename(p)
        if name not in trans:
            shutil.copyfile(p, os.path.join(out_dir, name))
            n_copied += 1
            n_same += 1
            byte_exact += 1
            continue
        entries, raw, txt, had_final_nl = parse_psf(p)
        # применяем переводы: (line_no -> [новые строки])
        repl = {}
        for line_no, orig, tr in trans[name]:
            e = None
            if line_no is None:
                # «голый» блок без !!-маркера: ищем в .psf ПО ТЕКСТУ
                # (первый ещё не занятый блок с тем же оригиналом)
                e = next((c for c in entries
                          if ''.join(c.lines) == ''.join(orig)
                          and c.line_no not in repl), None)
                if e is None:
                    n_bare_miss += 1
                    if n_bare_miss <= 5:
                        print(f'  ВНИМАНИЕ {name}: блок не найден по тексту '
                              f'({"".join(orig)[:40]!r}…) — пропущен',
                              file=sys.stderr)
                    continue
                n_bare += 1
                line_no = e.line_no
            else:
                for cand in entries:
                    if cand.line_no == line_no:
                        e = cand
                        break
            if e is None:
                raise RebuildError(
                    f'{name}: нет блока на строке {line_no} — файл перевода '
                    f'устарел? Перегенерируйте extract.')
            if ''.join(orig) != ''.join(e.lines):
                raise RebuildError(
                    f'{name}:{line_no}: оригинал в файле перевода не совпал '
                    f'с .psf.\n  файл: {"".join(e.lines)[:60]}…\n'
                    f'  перев:{"".join(orig)[:60]}…\n'
                    f'Перегенерируйте extract и перенесите переводы.')
            if not any(s.strip() for s in tr):
                continue                      # пусто — оставляем оригинал
            new_lines = [s for s in tr]
            if e.kind == 'text' and tr:
                check_indent(e.lines, tr, f'{name}:{line_no}')
            if e.kind == 'cs':
                # проверяем структуру CS: вопрос 《а》 《б»
                joined = ' '.join(new_lines)
                if not re.match(r'^CS\s.*《.*》.*《.*》\s*$', joined, re.S):
                    raise RebuildError(
                        f'{name}:{line_no}: перевод CS должен сохранить '
                        f'формат "CS вопрос 《вар1》 《вар2》": {joined[:80]!r}')
            repl[line_no] = new_lines
            n_repl += 1
        # собираем новый текст построчно
        old_lines = txt.split('\r\n')
        if had_final_nl:
            old_lines = old_lines[:-1]
        out_lines = []
        i = 0
        entry_by_line = {e.line_no: e for e in entries}
        while i < len(old_lines):
            e = entry_by_line.get(i + 1)
            if e and e.line_no in repl:
                out_lines.extend(repl[e.line_no])
                i += len(e.lines)
            else:
                out_lines.append(old_lines[i])
                i += 1
        body = '\r\n'.join(out_lines)
        if had_final_nl:
            body += '\r\n'
        if enc == 'utf8':
            # BOM после XOR-обфускации первым байтом буфера: маркер для
            # движка (Enc::UTF8 в detect_encoding), BOM срезается на load
            data = psf_encode_bytes(b'\xef\xbb\xbf' + encode_line(body, enc))
        else:
            data = psf_encode_bytes(encode_line(body, enc))
        dst = os.path.join(out_dir, name)
        open(dst, 'wb').write(data)
        if data == raw:
            byte_exact += 1
        n_same += 1
    msg = (f'rebuild: {n_same} файлов -> {out_dir} ({n_same - n_copied} '
           f'с переводом, {n_copied} скопировано без изменений); '
           f'заменено блоков: {n_repl}; байт-в-байт: {byte_exact}')
    if n_bare:
        msg += f'; «голых» блоков без !! найдено по тексту: {n_bare}'
        if n_bare_miss:
            msg += f' (и {n_bare_miss} НЕ найдено — см. предупреждения!)'
    if enc == 'utf8' and byte_exact != n_copied:
        msg += (' (репак utf8+BOM байт-в-байт с CP932-оригиналом не '
                'бывает; скопированные — дословно)')
    elif n_repl == 0 and byte_exact != n_same:
        msg += ' — ПРОВЕРИТЬ (пустые переводы должны давать байт-в-байт)'
    print(msg)
    return n_repl, byte_exact, n_same


# --------------------------------------------------------------- check ----

def check(script_dir, trans_path):
    trans, _ = load_translations(trans_path)
    files = sorted(glob.glob(os.path.join(script_dir, '*.psf')))
    by_name = {os.path.basename(p): p for p in files}
    n = problems = 0
    for name, entries in trans.items():
        if name not in by_name:
            print(f'  ! файла {name} нет в {script_dir}')
            problems += 1
            continue
        psf_entries, *_ = parse_psf(by_name[name])
        index = {e.line_no: e for e in psf_entries}
        for line_no, orig, tr in entries:
            n += 1
            if line_no is None:
                # «голый» блок: проверяем наличие по тексту
                if not any(''.join(e2.lines) == ''.join(orig)
                           for e2 in psf_entries):
                    print(f'  ! {name}: блок по тексту не найден '
                          f'({"".join(orig)[:40]!r}…)')
                    problems += 1
                continue
            e = index.get(line_no)
            if e is None:
                print(f'  ! {name}:{line_no}: блок исчез из .psf')
                problems += 1
            elif ''.join(orig) != ''.join(e.lines):
                print(f'  ! {name}:{line_no}: оригинал разошёлся')
                problems += 1
            elif any(s.strip() for s in tr) and e.kind == 'cs':
                joined = ' '.join(tr)
                if not re.match(r'^CS\s.*《.*》.*《.*》\s*$', joined, re.S):
                    print(f'  ! {name}:{line_no}: CS без 《》: '
                          f'{joined[:50]!r}')
                    problems += 1
    print(f'check: {n} блоков, проблем: {problems}')
    return problems


# --------------------------------------------------------------- stats ----

def stats(trans_path):
    trans, _ = load_translations(trans_path)
    total = done = 0
    per_file = []
    for name, entries in trans.items():
        t = d = 0
        for _ln, _o, tr in entries:
            t += 1
            if any(s.strip() for s in tr):
                d += 1
        total += t
        done += d
        if t:
            per_file.append((d / t, name, d, t))
    print(f'прогресс: {done}/{total} блоков '
          f'({100.0 * done / total if total else 0:.1f}%)')
    per_file.sort()
    for pct, name, d, t in per_file[:10]:
        if d < t:
            print(f'  {name}: {d}/{t}')
    return done, total


# ----------------------------------------------------------------- main ---

def main():
    ap = argparse.ArgumentParser(
        description='FGOS PSF перевод: extract / rebuild / check / stats')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('extract', help='вытащить текст в файл перевода')
    p.add_argument('inputs', nargs='+', metavar='вход',
                   help='.psf-файлы и/или каталоги со скриптами')
    p.add_argument('out_file', metavar='out',
                   help='файл .txt (всё в один) ИЛИ каталог: по одному .txt '
                        'на каждый .psf с текстом, имена те же (S1.psf -> '
                        'S1.txt)')
    p.add_argument('--force', action='store_true',
                   help='перезаписывать .txt, в которых уже есть переводы '
                        '(по умолчанию они не трогаются)')
    p = sub.add_parser('rebuild', help='собрать переведённые .psf')
    p.add_argument('script_dir')
    p.add_argument('trans_file',
                   help='файл перевода .txt ИЛИ каталог .txt-файлов')
    p.add_argument('out_dir')
    p.add_argument('--enc', default='cp932', choices=('cp932', 'cp1251', 'utf8'),
                   help='кодировка текста (русский = utf8)')
    p.add_argument('--all', action='store_true',
                   help='устарело: полный каталог (переведённые + '
                        'скопированные роутеры) собирается всегда')
    p = sub.add_parser('check', help='проверить файл перевода')
    p.add_argument('script_dir')
    p.add_argument('trans_file',
                   help='файл перевода .txt ИЛИ каталог .txt-файлов')
    p = sub.add_parser('stats', help='прогресс перевода')
    p.add_argument('trans_file',
                   help='файл перевода .txt ИЛИ каталог .txt-файлов')
    args = ap.parse_args()
    if args.cmd == 'extract':
        extract(args.inputs, args.out_file, force=args.force)
    elif args.cmd == 'rebuild':
        # out_dir — ПОЛНЫЙ каталог: переведённые .psf + байт-в-байт
        # копии безтекстовых роутеров; байт-в-байт при пустых переводах
        # — только для --enc cp932 (utf8+BOM и cp1251 меняют байты);
        # ошибки rebuild поднимают RebuildError с объяснением
        rebuild(args.script_dir, args.trans_file, args.out_dir, args.enc)
    elif args.cmd == 'check':
        sys.exit(1 if check(args.script_dir, args.trans_file) else 0)
    elif args.cmd == 'stats':
        stats(args.trans_file)


if __name__ == '__main__':
    main()
