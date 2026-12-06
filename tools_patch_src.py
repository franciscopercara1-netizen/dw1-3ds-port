#!/usr/bin/env python3
"""Copia del código del juego (dw_decomp/src) a gamesrc/src con los cambios que necesita para compilar en ARM.

1. Definiciones al estilo K&R (las usa el decomp para igualar el binario original):
       int32_t f(a, b)
           Tipo *a;
           int16_t b;
       {
   pasan a una definición con prototipo. Un parámetro declarado más chico que int (char/short) recibe el valor
   como int (como en K&R) y lo recorta en una variable local con su nombre original: el cuerpo ve lo mismo que en
   la PS1.
2. Direcciones fijas de la memoria baja de la PS1 (0x80000000-0x8008FFFF, debajo del programa principal): el juego
   usa ahí búferes ("GENERAL_BUFFER", tablas de orden) y lee datos de los overlays cargados por dirección (el TIM
   de la definitiva dentro de BTL_REL.BIN). En el port esa zona es el arreglo port_lowram: "(Tipo *)0x80052ae0"
   pasa a "((Tipo *)(port_lowram + 0x52ae0))". También en las cabeceras del decomp (las cambiadas van a inc/).
3. FIXES: arreglos puntuales (texto exacto -> reemplazo) por archivo, cada uno con su motivo.
"""
import os, re, sys

DECOMP = os.environ.get('DW_DECOMP', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'dw_decomp'))
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gamesrc')

SMALL = re.compile(r'^(?:unsigned |signed )?(?:char|short)$|^u?int(?:8|16)_t$|^[us](?:8|16)$')

KR = re.compile(r'// clang-format off\n(?P<head>[^\n]*?\b(?P<name>\w+)\((?P<args>[\w, ]*)\))\n'
                r'(?P<decls>(?:[ \t]+[^\n]*;\n)+)// clang-format on\n\{', re.M)


def kr_fix(m):
    head, args = m.group('head'), [a.strip() for a in m.group('args').split(',') if a.strip()]
    decl = {}
    for line in m.group('decls').strip().split('\n'):
        line = line.strip().rstrip(';')
        for part in [p.strip() for p in line.split(',')]:
            mm = re.match(r'^(.*?)([\s\*]+)(\w+)((?:\[[^\]]*\])*)$', part)
            if not mm:
                raise SystemExit('K&R no reconocido: ' + line)
            base = mm.group(1).strip() if mm.group(1).strip() else decl_base
            decl_base = base
            decl[mm.group(3)] = (base, mm.group(2).replace(' ', ''), mm.group(4))
    params, narrow = [], []
    for a in args:
        base, ptr, arr = decl.get(a, ('int', '', ''))
        if not ptr and not arr and SMALL.match(base):
            params.append(f'int {a}__arg')
            narrow.append(f'\t{base} {a} = ({base}){a}__arg;\n')
        else:
            params.append(f'{base} {ptr}{a}{arr}'.replace('  ', ' '))
    new_head = head[:head.rindex('(')] + '(' + (', '.join(params) if params else 'void') + ')'
    return new_head + '\n{\n' + ''.join(narrow)


LOWADDR = re.compile(r'\(\s*([A-Za-z_][\w ]*?\s*\*+)\s*\)\s*0x800([0-8][0-9a-fA-F]{4})\b')


def low_fix(s):
    return LOWADDR.subn(lambda m: f'(({m.group(1).strip()})(port_lowram + 0x{m.group(2).lower()}))', s)


# Arreglos puntuales: archivo -> [(texto, reemplazo, motivo)]
FIXES = {
    'src/main/game_menu.c': [
        ('\tfor (i = 1; i < MENU_OPTION_COUNT; sprite++, i++) {\n\t\tdisabled = 0;',
         '\tfor (i = 1; i < MENU_OPTION_COUNT; sprite++, i++) {\n\t\tif (i == 2)\n\t\t\tcontinue; /* port: "Digimon" lo muestra el panel de abajo */\n\t\tdisabled = 0;',
         'renderGameMenu: sin la opción Digimon (decisión del usuario: está en el panel)'),
        ('\tif (selection != MENU_OPTIONS[0].unknown) {\n\t\tMENU_OPTIONS[0].unknown = selection;',
         '\tif (selection == 2) /* port: se salta la opción Digimon */\n\t\tselection = ((POLLED_INPUT & ~POLLED_INPUT_PREVIOUS) & 0x8000) ? 1 : ((POLLED_INPUT & ~POLLED_INPUT_PREVIOUS) & 0x2000) ? 3 : MENU_OPTIONS[0].unknown;\n\tif (selection != MENU_OPTIONS[0].unknown) {\n\t\tMENU_OPTIONS[0].unknown = selection;',
         'tickGameMenu: el cursor no se para en Digimon'),
        ('\t\tif (UI_BOX_DATA[1].frame == 0) {\n\t\t\tTRIANGLE_MENU_STATE = 0;\n\t\t}',
         '\t\tif (UI_BOX_DATA[1].frame == 0) {\n\t\t\textern int port_menu_direct; void port_menu_back_to_field(void);\n\t\t\tif (port_menu_direct) port_menu_back_to_field(); /* port: abierto desde el panel */\n\t\t\telse TRIANGLE_MENU_STATE = 0;\n\t\t}',
         'tickTriangleMenu: el perfil (o Digimon) abierto desde la pantalla de abajo vuelve a caminar al cerrarse'),
    ],
    'src/btl/command_menu.c': [
        ('\tbase = ((COMBAT_DATA_PTR->player.numCommands[0] - 1) * 0xe) - 0x8c;\n\tif (GAME_STATE == 1) {\n\t\tBTL_drawHoveredCommandName();',
         '\treturn; /* port (rama Decode): las órdenes están en la pantalla de abajo */\n\tbase = ((COMBAT_DATA_PTR->player.numCommands[0] - 1) * 0xe) - 0x8c;\n\tif (GAME_STATE == 1) {\n\t\tBTL_drawHoveredCommandName();',
         'BTL_renderCommandMenu: sin el indicador de órdenes de arriba (pedido del usuario: el menú de abajo ya lo hace)'),
    ],
    'src/main/inventory.c': [
        ('\t\t\tif ((GAME_STATE == 0) && (UI_BOX_DATA[0].frame == 0)) {\n\t\t\t\tcloseTriangleMenu();\n\t\t\t\taddGameMenu();',
         '\t\t\tif ((GAME_STATE == 0) && (UI_BOX_DATA[0].frame == 0)) {\n\t\t\t\textern int port_menu_direct; void port_menu_back_to_field(void);\n\t\t\t\tif (port_menu_direct) port_menu_back_to_field(); /* port: abierto desde el panel: vuelve a caminar */\n\t\t\t\telse { closeTriangleMenu();\n\t\t\t\taddGameMenu(); }',
         'inventario abierto desde la pantalla de abajo: al cerrarlo se vuelve a caminar, no al menú del triángulo'),
    ],
    'src/main/anim.c': [
        ('\t\t\tMoveImage(&rect,\n\t\t\t\t  anim->textureX + ((**instrPtrPtr & 0xff00) >> 8),\n\t\t\t\t  anim->textureY + (*(*instrPtrPtr)++ & 0xff));',
         '\t\t\t{\n\t\t\t\tint16_t w = *(*instrPtrPtr)++;\n\t\t\t\tMoveImage(&rect, anim->textureX + ((w & 0xff00) >> 8), anim->textureY + (w & 0xff));\n\t\t\t}',
         'tickAnimation: el original lee x e y del mismo número, contando con que los argumentos se evalúan de izquierda a derecha (así lo hacía el compilador de la PS1); con GCC la y se leía antes y la x salía del número siguiente: la cara (ojos) se copiaba encima de la nariz'),
    ],
    'src/main/utils2.c': [
        ('\tuint8_t *nv;\n\n\tif (!isAsync) {', '\tuint8_t *nv;\n\n\tport_overlay_loaded(lib);\n\tif (!isAsync) {',
         'al cargar un overlay sus variables vuelven al valor inicial, como en la PS1 (shim/psyq/overlay.c)'),
    ],
    'src/main/overworld.c': [
        ('\t\tENTITY_TABLE[i + 2] = NULL;\n\t\tENTITY_TABLE[i + 2]->isOnMap = 0;', '\t\tENTITY_TABLE[i + 2] = NULL;',
         'escribe en el puntero que acaba de vaciar (en la PS1 cae en la dirección 0x34, del núcleo)'),
    ],
    'src/shop/script_menu.c': [
        ('\t\tif (ENTITY_TABLE[i]->type == 0x75) {', '\t\tif (ENTITY_TABLE[i] && ENTITY_TABLE[i]->type == 0x75) {',
         'lee ENTITY_TABLE[i] vacío (en la PS1 lee la dirección 0 sin fallar)'),
    ],
    'src/main/btl.c': [
        ('\t\tif (FLEE_DISABLED[0] != 0) {\n\t\t\tchance = 0;\n\t\t}',
         '\t\tif (FLEE_DISABLED[0] != 0) {\n\t\t\tchance = 0;\n\t\t}\n\t\tif (port_test_battle) {\n\t\t\tchance = -1000;\n\t\t}',
         'modo prueba de combate (ui/prueba.c): todos los enemigos en pantalla entran a la pelea'),
    ],
    'src/main/map.c': [
        ('\tGsSetLsMatrix(&GsWSMATRIX);\n\tloc = &entity->posData->location;\n\tradius = DIGIMON_DATA[entity->type].radius;',
         '\tGsSetLsMatrix(&GsWSMATRIX);\n\tif (entity->posData == NULL) {\n\t\treturn 1;\n\t}\n\tloc = &entity->posData->location;\n\tradius = DIGIMON_DATA[entity->type].radius;',
         'entityIsOffScreen con una entidad sin posData (al cargar el mapa del gimnasio verde): en la PS1 lee la dirección 0x78'),
    ],
    'src/main/efe.c': [
        ('CdlLOC *getEFEDATEntry(int32_t id)\n{\n\tint32_t sector;\n\tCdlLOC loc;',
         'CdlLOC *getEFEDATEntry(int32_t id)\n{\n\tint32_t sector;\n\tstatic CdlLOC loc;',
         'getEFEDATEntry devuelve la dirección de una variable local (en la PS1 se lee antes de que se pise; en C no '
         'está garantizado): static'),
    ],
    'src/std/std_effect.c': [
        ('(int32_t)EFE_SCRIPT_CONTEXT >= (int32_t)EFE_DATA_ITERATOR->model->modelPtr',
         'EFE_DATA_ITERATOR->model->modelPtr != NULL && (uint32_t)EFE_SCRIPT_CONTEXT >= (uint32_t)EFE_DATA_ITERATOR->model->modelPtr',
         'spawnEFESubEffect: compara punteros como números con signo; en la PS1 las direcciones (0x80...) son negativas, así que un efecto sin modelo (modelPtr NULL) igual encuentra lugar. En el port las direcciones son positivas y esos efectos (la Llama Bebé de Agumon, proyectiles) no arrancaban'),
    ],
    'src/vs/vs_effect.c': [
        ('(int32_t)EFE_SCRIPT_CONTEXT >= (int32_t)EFE_DATA_ITERATOR->model->modelPtr',
         'EFE_DATA_ITERATOR->model->modelPtr != NULL && (uint32_t)EFE_SCRIPT_CONTEXT >= (uint32_t)EFE_DATA_ITERATOR->model->modelPtr',
         'spawnEFESubEffect: compara punteros como números con signo; en la PS1 las direcciones (0x80...) son negativas, así que un efecto sin modelo (modelPtr NULL) igual encuentra lugar. En el port las direcciones son positivas y esos efectos (la Llama Bebé de Agumon, proyectiles) no arrancaban'),
    ],
    'src/btl/battle_effect.c': [
        ('(int32_t)EFE_SCRIPT_CONTEXT >= (int32_t)EFE_DATA_ITERATOR->model->modelPtr',
         'EFE_DATA_ITERATOR->model->modelPtr != NULL && (uint32_t)EFE_SCRIPT_CONTEXT >= (uint32_t)EFE_DATA_ITERATOR->model->modelPtr',
         'spawnEFESubEffect: compara punteros como números con signo; en la PS1 las direcciones (0x80...) son negativas, así que un efecto sin modelo (modelPtr NULL) igual encuentra lugar. En el port las direcciones son positivas y esos efectos (la Llama Bebé de Agumon, proyectiles) no arrancaban'),
        ('\tfor (i = 0; i < 8; i++) {\n\t\tBTL_BUFF_TRAILS[i].frame = -1;\n\t}',
         '\tfor (i = 0; i < 1; i++) {\n\t\tBTL_BUFF_TRAILS[i].frame = -1;\n\t}',
         'BTL_initializeBuffTrails: el original escribe 8 elementos de un arreglo de 1; en la PS1 lo que sobra cae fuera '
         'del overlay, en el port pisaba BTL_FINISHER_SEGMENT_X (el cartel FINISH!! salía "NISH!!")'),
    ],
    'src/mov/mov.c': [
        ('\tDRAWENV draw;\n', '\tDRAWENV draw = { 0 };\n',
         'PutDrawEnv con un DRAWENV sin iniciar: si la basura pide borrar el fondo, tapa parte de la película'),
    ],
}

# El parche al español (DW-Esp) también cambia instrucciones del ejecutable y de los overlays: acá en C, según
# port_esp (1 si el disco es el parcheado; shim/psyq/esp.c). ESP(jp, es) elige el valor. Los cambios salen de
# comparar el SLPS_017.97 y los *_REL.BIN originales con los parcheados (tools/esp.py hace los datos).
ESP_FIXES = {
    'src/main/font.c': [
        ('\t\tdrawGlyph(codepoint, x, y);\n\t\tx += GLYPH_WIDTH;', '\t\tdrawGlyph(codepoint, x, y);\n\t\tx += ESP(GLYPH_WIDTH, 8);',
         'drawString: letra de 8 de ancho'),
    ],
    'src/main/script_textbox.c': [
        ('#elif !VERSION_IS(EU)\n\t\t\tpos += 0xc;\n#endif', '#elif !VERSION_IS(EU)\n\t\t\tpos += ESP(0xc, 8);\n#endif',
         'drawString2: letra de 8 de ancho'),
    ],
    'src/main/game_menu.c': [
        ('renderString(0, (n * 12) + 0x28, -0x25, 0x30, 0xc, 0xb4, 0x18, 5, 1);',
         'renderString(0, (n * 12) + ESP(0x28, 0x1a), -0x25, 0x30, 0xc, 0xb4, 0x18, 5, 1);', 'renderPlayerInfoView'),
    ],
    'src/main/map.c': [
        ('#elif !VERSION_IS(US)\n\trenderString(0, -12 - (length / 2) * 6, -6, (length / 2) * 12, 12, 0,',
         '#elif !VERSION_IS(US)\n\trenderString(0, ESP(-12, 12) - (length / 2) * 6, ESP(-6, -4), (length / 2) * 12, 12, 0,',
         'renderMapName'),
    ],
    'src/main/script_interp.c': [
        ('#else\n\tSCRIPT_OFFSET_PTR = SCRIPT_OFFSET_TABLE;\n\tMAP_SCRIPT_PTR = MAP_SCRIPT_BUFFER;\n#endif',
         '#else\n\tSCRIPT_OFFSET_PTR = ESP_PS1(SCRIPT_OFFSET_TABLE, 0x80160b84);\n\tMAP_SCRIPT_PTR = ESP_PS1(MAP_SCRIPT_BUFFER, 0x80160f84);\n#endif',
         'initializeScripts: el parche achica la tabla de guiones (deja lugar a su tabla de objetos)'),
        ('readFileSection(MAIN_D_80130388, SCRIPT_OFFSET_PTR, 0, 0x2000);',
         'readFileSection(MAIN_D_80130388, SCRIPT_OFFSET_PTR, 0, ESP(0x2000, 0x800));', 'initializeScripts'),
        ('\tACTIVE_BGM_TRACK = variant;\n\tstopBGM();\n\tplayMusic(font, variant);\n}\n\nvoid updateBGM',
         '\tACTIVE_BGM_TRACK = variant;\n\tif (!port_esp)\n\t\tstopBGM();\n\tplayMusic(font, variant);\n}\n\nvoid updateBGM', 'playBGM'),
        ('\tACTIVE_BGM_TRACK = variant;\n\tstopBGM();\n\tplayMusic(font, variant);\n}\n\nvoid scriptUnloadModel',
         '\tACTIVE_BGM_TRACK = variant;\n\tif (!port_esp)\n\t\tstopBGM();\n\tplayMusic(font, variant);\n}\n\nvoid scriptUnloadModel', 'forceUpdateBGM'),
        ('\t\tMAIN_D_80134FEC = 1;\n\n\t\tresetBGM();', '\t\tMAIN_D_80134FEC = 1;\n\n\t\tif (!port_esp)\n\t\t\tresetBGM();',
         'scriptInstructionFBtoFF'),
    ],
    'src/main/script_common.c': [
        ('#if !VERSION_IS(US)\n\t*out++ = 0xc;\n\t*out++ = 0;\n\tout = intToStringSJIS(out, SHOP_ITEM_PRICE, 5, 0);\n\tout = intToStringSJIS(out, SHOP_AMOUNT, 2, 0);',
         '#if !VERSION_IS(US)\n\t*out++ = ESP(0xc, 8);\n\t*out++ = 0;\n\tout = intToStringSJIS(out, SHOP_ITEM_PRICE, ESP(5, 6), 0);\n\tout = intToStringSJIS(out, SHOP_AMOUNT, ESP(2, 3), 0);',
         'updateItemMenuAmountBoxString'),
        ('\t\t*out++ = 0x82;\n\t\t*out++ = 0x85;', '\t\t*out++ = ESP(0x82, 0x89);\n\t\t*out++ = ESP(0x85, 0x45);', 'calculateItemListStrings: marca'),
        ('#else\n\tout = padWithSpaces(out, 8, len);', '#else\n\tout = padWithSpaces(out, ESP(8, 0xc), len);', 'calculateItemListStrings'),
    ],
    'src/main/inventory.c': [
        ('if (i == ITEM_PARA[INVENTORY.types.array[j]].sortingValue) {', 'if (i == ESP_ITEMS[INVENTORY.types.array[j]].sortingValue) {',
         'sortItems: orden alfabético en español (tabla de objetos del parche)'),
    ],
    'src/main/btl.c': [
        ('if ((ENTITY_TABLE[entityId]->type >= 0x43) &&', 'if ((ENTITY_TABLE[entityId]->type >= ESP(0x43, 1)) &&', 'loadBattleData'),
        ('playMusic(0x21, ENEMY_MUSIC_MAPPING[ENTITY_TABLE[entityId]->type - 0x43]);',
         'playMusic(0x21, ESP_PS1(ENEMY_MUSIC_MAPPING, 0x80134840)[ENTITY_TABLE[entityId]->type - ESP(0x43, 0)]);', 'loadBattleData'),
    ],
    'src/btl/battle_hud.c': [
        ('BATTLE_END_PEN_X += 0xc;', 'BATTLE_END_PEN_X += ESP(0xc, 8);', 'BTL_drawBattleEndText'),
    ],
    'src/shop/script_menu.c': [
        ('\t\tv = 0x48;\n\t} else {', '\t\tv = ESP(0x48, 0x30);\n\t} else {', 'renderNameDisplayBox'),
        ('#else\n\t\tv = 0x54;\n#endif', '#else\n\t\tv = ESP(0x54, 0x38);\n#endif', 'renderNameDisplayBox'),
        ('for (i = 0; i < 6; i++, sx += 0xe, v += GLYPH_WIDTH) {\n\t\trenderString(0, sx, y6, GLYPH_WIDTH, 0xc, v, 0, 4, 1);',
         'for (i = 0; i < 6; i++, sx += 0xe, v += ESP(GLYPH_WIDTH, 8)) {\n\t\trenderString(0, sx, y6, ESP(GLYPH_WIDTH, 8), 0xc, v, 0, 4, 1);',
         'renderNameDisplayBox'),
        ('for (k = 0; k < 5; k++, x += 18, texX += GLYPH_WIDTH) {\n\t\t\t\trenderString(0, x, y, GLYPH_WIDTH, 12, texX, ty, 5, 1);',
         'for (k = 0; k < 5; k++, x += 18, texX += ESP(GLYPH_WIDTH, 8)) {\n\t\t\t\trenderString(0, x, y, ESP(GLYPH_WIDTH, 8), 12, texX, ty, 5, 1);',
         'renderNamingBox (los dos lazos)'),
    ],
    'src/dget/dget.c': [
        ('\t\t*str++ = 0x93;\n\t\t*str++ = 0xfa;', '\t\t*str++ = ESP(0x93, 0x81);\n\t\t*str++ = ESP(0xfa, 0x40);', 'buildScheduleLabels'),
        ('for (i = 0; i < 5; i++, sx += 0x33, cellOff += 0x24) {\n\t\trenderString(0, sx, sy, 0x24, 0xc, cellOff, textOff, 4, 1);',
         'for (i = 0; i < 5; i++, sx += 0x33, cellOff += ESP(0x24, 0x18)) {\n\t\trenderString(0, sx, sy, ESP(0x24, 0x18), 0xc, cellOff, textOff, 4, 1);',
         'renderTournamentSchedule'),
        ('for (i = 0, cellOff = 0; i < 5; i++, sx += 0x33, cellOff += 0x18) {\n\t\t\trenderString(0, sx, sy, 0x18, 0xc, cellOff, textOff, 4, 1);',
         'for (i = 0, cellOff = 0; i < 5; i++, sx += 0x33, cellOff += ESP(0x18, 0x12)) {\n\t\t\trenderString(0, sx, sy, ESP(0x18, 0x10), 0xc, cellOff, textOff, 4, 1);',
         'renderTournamentSchedule'),
    ],
    'src/endi/endi.c': [
        ('\t\t\tplaySound(8, 1);\n\t\t\tstate->phase = 2;', '\t\t\tif (!port_esp)\n\t\t\t\tplaySound(8, 1);\n\t\t\tstate->phase = 2;', 'ENDI_updateEnding'),
        ('\treturn playSound(8, 0);\n}', '\treturn port_esp ? 0 : playSound(8, 0);\n}', 'ENDI_tickEnding'),
    ],
    'src/fish/fish.c': [
        ('ITEM_NAME(', 'ITEM_NAME_JP(', 'la pesca no usa la tabla de objetos del parche'),
    ],
    'src/main/main_menu.c': [
        ('#define NO_TEXT_U 0xc\n#define NO_TEXT_W 0x24', '#define NO_TEXT_U ESP(0xc, 0x18)\n#define NO_TEXT_W ESP(0x24, 0x18)', '"no" más angosto'),
    ],
}
# textos que el parche movió: (archivo, función, símbolo) -> dirección PS1 nueva
ESP_STRS = {('src/main/main_menu.c', 'drawMainMenuStrings'): {
    'MAIN_D_80131278': 0x80139cbe, 'MAIN_D_80131290': 0x80139cda, 'MAIN_D_801312A0': 0x80139cfc,
    'MAIN_D_801312B8': 0x80139d26, 'MAIN_D_801312D0': 0x80139d4a, 'MAIN_D_801312E4': 0x80139d64,
    'MAIN_D_80139DF4': 0x80139d84, 'MAIN_D_801312FC': 0x80129ab0, 'MAIN_D_80131318': 0x80129bcc,
    'MAIN_D_80131328': 0x80129e34, 'MAIN_D_8013136C': 0x80139dea, 'MAIN_D_80131378': 0x80139dfe,
    'MAIN_D_80131390': 0x80139e90, 'MAIN_D_801313B0': 0x80129dec, 'MAIN_D_8013134C': 0x80129ab0,
    'MAIN_D_801313E4': 0x80139ed0, 'MAIN_D_80131400': 0x80139ef8, 'MAIN_D_8013141C': 0x80139f1e,
    'MAIN_D_80139F6C': 0x80139e76, 'MAIN_D_80131460': 0x80139e4c, 'MAIN_D_8013147C': 0x80139f36,
    'MAIN_D_80139FBC': 0x80139f60, 'MAIN_D_80139FCC': 0x80139f84, 'MAIN_D_801314B0': 0x80139fc0,
    'MAIN_D_801314C8': 0x80139ff0, 'MAIN_D_80131500': 0x8013a020, 'MAIN_D_8013151C': 0x8013a046,
    'MAIN_D_80131568': 0x80136bfa, 'MAIN_D_80131580': 0x8013a070, 'MAIN_D_801315A0': 0x8013a098}}


def function_span(s, name):
    m = re.search(r'^[A-Za-z_][^\n;]*\b' + name + r'\([^;{]*\)\s*\{', s, re.M)
    if not m:
        return None
    end = s.index('\n}', m.end())
    return m.start(), end


def esp_strs(rel, s):
    for (f, fn), syms in ESP_STRS.items():
        if f != rel:
            continue
        span = function_span(s, fn)
        if not span:
            raise SystemExit(f'{rel}: no está la función {fn}')
        body = s[span[0]:span[1]]
        for sym, addr in syms.items():
            body, k = re.subn(r'\b' + sym + r'\b', f'ESP_PS1({sym}, {addr:#x})', body)
            if not k:
                raise SystemExit(f'{rel}: {fn} no usa {sym}')
        s = s[:span[0]] + body + s[span[1]:]
    return s


def main():
    n_kr = n_low = 0
    for root, _, files in os.walk(os.path.join(DECOMP, 'include')):
        for f in files:
            if f.endswith('.h'):
                src = os.path.join(root, f)
                s, k = low_fix(open(src, encoding='utf-8').read())
                if f == 'item.h':
                    old = '#define ITEM_NAME(type) ITEM_PARA[type].name'
                    assert old in s
                    s = s.replace(old, '#define ITEM_NAME_JP(type) ITEM_PARA[type].name\n'
                                  '#define ITEM_NAME(type) ESP_ITEMS[type].name  /* el parche al español usa su propia tabla */')
                    k += 1
                if k:
                    n_low += k
                    dst = os.path.join(os.path.dirname(OUT), 'inc', os.path.relpath(src, os.path.join(DECOMP, 'include')))
                    os.makedirs(os.path.dirname(dst), exist_ok=True)
                    open(dst, 'w', encoding='utf-8').write(s)
    for root, _, files in os.walk(os.path.join(DECOMP, 'src')):
        for f in files:
            if not f.endswith('.c'):
                continue
            src = os.path.join(root, f)
            rel = os.path.relpath(src, DECOMP)
            s = open(src, encoding='utf-8').read()
            s, k = KR.subn(kr_fix, s)
            n_kr += k
            s, k = low_fix(s)
            n_low += k
            for old, new, why in FIXES.get(rel, []) + ESP_FIXES.get(rel, []):
                if old not in s:
                    raise SystemExit(f'{rel}: no está el texto del arreglo "{why}"')
                s = s.replace(old, new)
            s = esp_strs(rel, s)
            dst = os.path.join(OUT, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            if not os.path.exists(dst) or open(dst, encoding='utf-8').read() != s:
                open(dst, 'w', encoding='utf-8').write(s)
    print('definiciones K&R convertidas:', n_kr, '- direcciones de memoria baja:', n_low)


if __name__ == '__main__':
    main()
