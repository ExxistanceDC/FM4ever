// The new texts of the online achievements made earnable offline (Show
// Off's, Time Attacker's and Drifting Star's; the other languages are
// FM4ever's own translations from the game's wording in each).
//
// - The achievements' texts (the table the SDK shows: the toast, My Profile > ACHIEVEMENTS): the loaded table's
//   description and locked description of each rewritten achievement, in the language the game shows its text in
//   (user_language and user_country, as the game's resolver reads them: TextLanguage).
// - The titles' TITLE DETAILS (EDIT PLAYERCARD > EDIT TITLE): IDS_UnlockDescription_<row> of
//   List_BadgeAndTitleUnlocks.str, read through sub_823A4410 (game\prompt_strings.cpp's hook calls
//   ReplaceTitleText). The text is replaced only when the one the game found is one of the game's own versions
//   of that row (their FNV-1a hashes, offline_achievements_hashes.inc, made by a development tool),
//   and the hash names its language. Nothing of the game's text is kept here.
#include "game/offline_achievements_text.h"

#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/flags.h>
#include <rex/system/kernel_state.h>

#include "game/guest_call.h"

namespace fm4::offline_achievements {
namespace {

// The game's string-table languages.
enum Language : uint8_t { EN, GB, DE, FR, ES, MX, IT, JP, KO, CHT, BR, PL, RU, CZ, HU, NL, kLanguages };

struct Text {
  uint32_t row;  // the title's unlock row
  const char* text[kLanguages];
};

// clang-format off
const Text kTitles[] = {
  {1052, {"Win a race at the Nürburgring Nordschleife Full track in the 2012 Porsche 911 GT2 RS.",
          "Win a race at the Nürburgring Nordschleife Full track in the 2012 Porsche 911 GT2 RS.",
          "Gewinnen Sie ein Rennen auf der Gesamtstrecke der Nordschleife im 2012er Porsche 911 GT2 RS.",
          "Remportez une course sur la Nordschleife de Nürburgring au volant d'une Porsche 911 GT2 RS 2012.",
          "Gana una carrera en el circuito completo Nürburgring Nordschleife con el Porsche 911 GT2 RS de 2012.",
          "Gana una carrera en el circuito completo Nürburgring Nordschleife con el Porsche 911 GT2 RS 2012.",
          "Vinci una gara sul tracciato completo Nürburgring Nordschleife a bordo della Porsche 911 GT2 RS del 2012.",
          "Nürburgring Nordschleife Full コースで 2012 Porsche 911 GT2 RS を使ってレースに優勝しよう",
          "2012 Porsche 911 GT2 RS로 Nürburgring Nordschleife Full 트랙에서 진행되는 레이스에서 승리하십시오.",
          "駕駛 2012 年份 Porsche 911 GT2 RS，在 Nürburgring Nordschleife Full 賽道上贏得比賽。",
          "Vença uma corrida na pista Nürburgring Nordschleife completa com o Porsche 911 GT2 RS 2012.",
          "Wygraj wyścig na pełnym torze Nürburgring Nordschleife, prowadząc Porsche 911 GT2 RS z 2012.",
          "Выиграйте гонку на трассе Nürburgring Nordschleife Full Circuit за рулем Porsche 911 GT2 RS 2012 года выпуска.",
          "Vyhrajte závod na úplném okruhu Nürburgring Nordschleife ve voze Porsche 911 GT2 RS z roku 2012.",
          "Verseny megnyerése a teljes Nürburgring Nordschleife pályán a 2012 Porsche 911 GT2 RS volánja mögött.",
          "Win een race op het volledige traject van de Nürburgring Nordschleife met de 2012 Porsche 911 GT2 RS."}},
  {1053, {"Win a race in the 2011 Porsche Flying Lizard 911 GT3-RSR (997).",
          "Win a race in the 2011 Porsche Flying Lizard 911 GT3-RSR (997).",
          "Gewinnen Sie ein Rennen im 2011er Porsche Flying Lizard 911 GT3-RSR (997).",
          "Remportez une course au volant d'une Porsche Flying Lizard 911 GT3-RSR (997) de 2011.",
          "Gana una carrera con el Porsche Flying Lizard 911 GT3-RSR (997) de 2011.",
          "Gana una carrera con el Porsche Flying Lizard 911 GT3-RSR (997) nº 45 2011.",
          "Vinci una gara a bordo della Porsche Flying Lizard 911 GT3-RSR (997) del 2011.",
          "2011 Porsche Flying Lizard 911 GT3-RSR(997) でレースに優勝しよう",
          "2011 Porsche Flying Lizard 911 GT3-RSR(997)로 레이스에서 승리하십시오.",
          "駕駛 2011 年份 Porsche Flying Lizard 911 GT3-RSR(997) 贏得比賽。",
          "Vença uma corrida com o Porsche Flying Lizard 911 GT3-RSR (997) 2011.",
          "Wygraj wyścig, prowadząc Porsche Flying Lizard 911 GT3-RSR (997) z roku 2011.",
          "Выиграйте гонку за рулем Porsche Flying Lizard 911 GT3-RSR (997) 2011 года выпуска.",
          "Vyhrajte závod ve voze Porsche Flying Lizard 911 GT3-RSR (997) z roku 2011.",
          "Verseny megnyerése a 2011 Porsche Flying Lizard 911 GT3-RSR (997) volánja mögött.",
          "Win een race met de 2011 Porsche Flying Lizard 911 GT3-RSR (997)."}},
  {1054, {"Complete 5 circuit races in the 2010 Porsche 911 Sport Classic.",
          "Complete 5 circuit races in the 2010 Porsche 911 Sport Classic.",
          "Schließen Sie 5 Rundstreckenrennen im 2010er Porsche 911 Sport Classic ab.",
          "Terminez 5 courses sur circuit au volant d'une Porsche 911 Sport Classic 2010.",
          "Completa 5 carreras de circuito con el Porsche 911 Sport Classic de 2010.",
          "Completa 5 carreras de circuito con el Porsche 911 Sport Classic 2010.",
          "Completa 5 gare su circuito a bordo della Porsche 911 Sport Classic del 2010.",
          "2010 Porsche 911 Sport Classic で 5 つのサーキット レースを完走しよう",
          "2010 Porsche 911 Sport Classic으로 5개의 서킷 레이스를 완료하십시오.",
          "駕駛 2010 年份 Porsche 911 Sport Classic 完成 5 場環道賽。",
          "Conclua 5 corridas de circuito com o Porsche 911 Sport Classic 2010.",
          "Ukończ 5 wyścigów na torze, prowadząc Porsche 911 Sport Classic z roku 2010.",
          "Завершите 5 кольцевых гонок за рулем Porsche 911 Sport Classic 2010 года выпуска.",
          "Dokončete 5 závodů na okruhu ve voze Porsche 911 Sport Classic z roku 2010.",
          "5 körverseny befejezése a 2010 Porsche 911 Sport Classic volánja mögött.",
          "Voltooi 5 circuitraces met de 2010 Porsche 911 Sport Classic."}},
  {1055, {"Complete 3 circuit races in the 2010 Porsche Panamera Turbo.",
          "Complete 3 circuit races in the 2010 Porsche Panamera Turbo.",
          "Schließen Sie 3 Rundstreckenrennen im 2010er Porsche Panamera Turbo ab.",
          "Terminez 3 courses sur circuit au volant d'une Porsche Panamera Turbo de 2010.",
          "Completa 3 carreras de circuito con el Porsche Panamera Turbo de 2010.",
          "Completa 3 carreras de circuito con el Porsche Panamera Turbo 2010.",
          "Completa 3 gare su circuito a bordo della Porsche Panamera Turbo del 2010.",
          "2010 Porsche Panamera Turbo で 3 つのサーキット レースを完走しよう",
          "2010 Porsche Panamera Turbo로 3개의 서킷 레이스를 완료하십시오.",
          "駕駛 2010 年份 Porsche Panamera Turbo 完成 3 場環道賽。",
          "Conclua 3 corridas de circuito com o Porsche Panamera Turbo 2010.",
          "Ukończ 3 wyścigi na torze, prowadząc Porsche Panamera Turbo z roku 2010.",
          "Завершите 3 кольцевые гонки за рулем Porsche Panamera Turbo 2010 года выпуска.",
          "Dokončete 3 závody na okruhu ve voze Porsche Panamera Turbo z roku 2010.",
          "3 körverseny befejezése a 2010 Porsche Panamera Turbo volánja mögött.",
          "Voltooi 3 circuitraces met de 2010 Porsche Panamera Turbo."}},
  {1057, {"Complete 3 circuit races in the 2007 Porsche 911 GT3 RS (997).",
          "Complete 3 circuit races in the 2007 Porsche 911 GT3 RS (997).",
          "Schließen Sie 3 Rundstreckenrennen im 2007er Porsche 911 GT3 RS (997) ab.",
          "Terminez 3 courses sur circuit au volant d'une Porsche 911 GT3 RS (997) de 2007.",
          "Completa 3 carreras de circuito con el Porsche 911 GT3 RS (997) de 2007.",
          "Completa 3 carreras de circuito con el Porsche 911 GT3 RS (997) 2007.",
          "Completa 3 gare su circuito a bordo della Porsche 911 GT3 RS (997) del 2007.",
          "2007 Porsche 911 GT3 RS (997) で 3 つのサーキット レースを完走しよう",
          "2007 Porsche 911 GT3 RS(997)로 3개의 서킷 레이스를 완료하십시오.",
          "駕駛 2007 年份 Porsche 911 GT3 RS (997) 完成 3 場環道賽。",
          "Conclua 3 corridas de circuito com o Porsche 911 GT3 RS (997) 2007.",
          "Ukończ 3 wyścigi na torze, prowadząc Porsche 911 GT3 RS (997) z roku 2007.",
          "Завершите 3 кольцевые гонки за рулем Porsche 911 GT3 RS (997) 2007 года выпуска.",
          "Dokončete 3 závody na okruhu ve voze Porsche 911 GT3 RS (997) z roku 2007.",
          "3 körverseny befejezése a 2007 Porsche 911 GT3 RS (997) volánja mögött.",
          "Voltooi 3 circuitraces met de 2007 Porsche 911 GT3 RS (997)."}},
  {1059, {"Win a race in the 2003 Porsche Carrera GT.",
          "Win a race in the 2003 Porsche Carrera GT.",
          "Gewinnen Sie ein Rennen im 2003er Porsche Carrera GT.",
          "Remportez une course au volant d'une Porsche Carrera GT de 2003.",
          "Gana una carrera con el Porsche Carrera GT de 2003.",
          "Gana una carrera con el Porsche Carrera GT 2003.",
          "Vinci una gara a bordo della Porsche Carrera GT del 2003.",
          "2003 Porsche Carrera GT でレースに優勝しよう",
          "2003 Porsche Carrera GT로 레이스에서 승리하십시오.",
          "駕駛 2003 年份 Porsche Carrera GT 贏得比賽。",
          "Vença uma corrida com o Porsche Carrera GT 2003.",
          "Wygraj wyścig, prowadząc Porsche Carrera GT z roku 2003.",
          "Выиграйте гонку за рулем Porsche Carrera GT 2003 года выпуска.",
          "Vyhrajte závod ve voze Porsche Carrera GT z roku 2003.",
          "Verseny megnyerése a 2003 Porsche Carrera GT volánja mögött.",
          "Win een race met de 2003 Porsche Carrera GT."}},
  {1063, {"Complete 5 circuit races in the 1982 Porsche 911 Turbo 3.3.",
          "Complete 5 circuit races in the 1982 Porsche 911 Turbo 3.3.",
          "Schließen Sie 5 Rundstreckenrennen im 1982er Porsche 911 Turbo 3.3 ab.",
          "Terminez 5 courses sur circuit au volant d'une Porsche 911 Turbo 3.3 de 1982.",
          "Completa 5 carreras de circuito con el Porsche 911 Turbo 3.3 de 1982.",
          "Completa 5 carreras de circuito con el Porsche 911 Turbo 3.3 1982.",
          "Completa 5 gare su circuito a bordo della Porsche 911 Turbo 3.3 del 1982.",
          "1982 Porsche 911 Turbo 3.3 で 5 つのサーキット レースを完走しよう",
          "1982 Porsche 911 Turbo 3.3으로 5개의 서킷 레이스를 완료하십시오.",
          "駕駛 1982 年份 Porsche 911 Turbo 3.3 完成 5 場環道賽。",
          "Conclua 5 corridas de circuito com o Porsche 911 Turbo 3.3 1982.",
          "Ukończ 5 wyścigów na torze, jadąc Porsche 911 Turbo 3.3 z 1982 r.",
          "Завершите 5 кольцевых гонок за рулем Porsche 911 Turbo 3.3 1982 года выпуска.",
          "Dokončete 5 závodů na okruhu ve voze Porsche 911 Turbo 3.3 z roku 1982.",
          "5 körverseny befejezése az 1982 Porsche 911 Turbo 3.3 volánja mögött.",
          "Voltooi 5 circuitraces met de 1982 Porsche 911 Turbo 3.3."}},
  {1064, {"Win a race in the 1973 Porsche 911 Carrera RS.",
          "Win a race in the 1973 Porsche 911 Carrera RS.",
          "Gewinnen Sie ein Rennen im 1973er Porsche 911 Carrera RS.",
          "Remportez une course au volant d'une Porsche 911 Carrera RS de 1973.",
          "Gana una carrera con el Porsche 911 Carrera RS de 1973.",
          "Gana una carrera con el Porsche 911 Carrera RS 1973.",
          "Vinci una gara a bordo della Porsche 911 Carrera RS del 1973.",
          "1973 Porsche 911 Carrera RS でレースに優勝しよう",
          "1973 Porsche 911 Carrera RS로 레이스에서 승리하십시오.",
          "駕駛 1973 年份 Porsche 911 Carrera RS 贏得比賽。",
          "Vença uma corrida com o Porsche 911 Carrera RS 1973.",
          "Wygraj wyścig, jadąc Porsche 911 Carrera RS z 1973 r.",
          "Выиграйте гонку за рулем Porsche 911 Carrera RS 1973 года выпуска.",
          "Vyhrajte závod ve voze Porsche 911 Carrera RS z roku 1973.",
          "Verseny megnyerése az 1973 Porsche 911 Carrera RS volánja mögött.",
          "Win een race met de 1973 Porsche 911 Carrera RS."}},
  {1060, {"Win a race on any Point-To-Point track in the 1987 Porsche 959.",
          "Win a race on any Point-To-Point track in the 1987 Porsche 959.",
          "Gewinnen Sie ein Rennen auf einer beliebigen Etappenstrecke im 1987er Porsche 959.",
          "Remportez une course par étapes au volant d'une Porsche 959 de 1987.",
          "Gana una carrera en cualquier circuito de punto a punto con el Porsche 959 de 1987.",
          "Gana una carrera en cualquier circuito de Punto a punto con el Porsche 959 1987.",
          "Vinci una gara su qualsiasi tracciato per gara su percorso a bordo della Porsche 959 del 1987.",
          "1987 Porsche 959 で任意の Point-To-Point コースのレースに優勝しよう",
          "1987 Porsche 959로 포인트 투 포인트 트랙에서 진행되는 레이스를 1회 승리하십시오.",
          "駕駛 1987 年份 Porsche 959，在任何定點賽賽道上贏得 1 場比賽。",
          "Vença uma corrida em qualquer pista Ponto a Ponto com o Porsche 959 1987.",
          "Wygraj wyścig na dowolnej trasie z punktu A do B, prowadząc Porsche 959 z roku 1987.",
          "Выиграйте любую гонку ''от точки к точке'' за рулем Porsche 959 1987 года выпуска.",
          "Vyhrajte závod na libovolné trati z bodu A do bodu B ve voze Porsche 959 z roku 1987.",
          "Verseny megnyerése valamelyik Szakaszverseny pályán az 1987 Porsche 959 volánja mögött.",
          "Win een punt-naar-punt-race met de 1987 Porsche 959."}},
  {1061, {"Complete 5 circuit races in the 1989 Porsche 944 Turbo.",
          "Complete 5 circuit races in the 1989 Porsche 944 Turbo.",
          "Schließen Sie 5 Rundstreckenrennen im 1989er Porsche 944 Turbo ab.",
          "Terminez 5 courses sur circuit au volant d'une Porsche 944 Turbo de 1989.",
          "Completa 5 carreras de circuito con el Porsche 944 Turbo de 1989.",
          "Completa 5 carreras de circuito con el Porsche 944 Turbo 1989.",
          "Completa 5 gare su circuito a bordo della Porsche 944 Turbo del 1989.",
          "1989 Porsche 944 Turbo で 5 つのサーキット レースを完走しよう",
          "1989 Porsche 944 Turbo로 5개의 서킷 레이스를 완료하십시오.",
          "駕駛 1989 年份 Porsche 944 Turbo 完成 5 場環道賽。",
          "Conclua 5 corridas de circuito com o Porsche 944 Turbo 1989.",
          "Ukończ 5 wyścigów na torze, prowadząc Porsche 944 Turbo z roku 1989.",
          "Завершите 5 кольцевых гонок за рулем Porsche 944 Turbo 1989 года выпуска.",
          "Dokončete 5 závodů na okruhu ve voze Porsche 944 Turbo z roku 1989.",
          "5 körverseny befejezése az 1989 Porsche 944 Turbo volánja mögött.",
          "Voltooi 5 circuitraces met de 1989 Porsche 944 Turbo."}},
  {1062, {"Win a race on the Le Mans Old Mulsanne Circuit in the 1987 Racing Porsche AG 962c.",
          "Win a race on the Le Mans Old Mulsanne Circuit in the 1987 Racing Porsche AG 962c.",
          "Gewinnen Sie ein Rennen auf dem alten Le Mans-Mulsanne-Circuit im 1987er Racing Porsche AG 962c.",
          "Remportez une course sur l'ancien circuit complet du Mans au volant d'une Racing Porsche AG 962c de 1987.",
          "Gana una carrera en Le Mans Old Mulsanne Circuit con el Racing Porsche AG 962c de 1987.",
          "Gana una carrera en Le Mans Old Mulsanne Circuit con el Porsche de carreras AG 962c nº 17 1987.",
          "Vinci una gara sul circuito Le Mans Old Mulsanne a bordo della Racing Porsche AG 962c del 1987.",
          "1987 Racing Porsche AG 962c で Le Mans Old Mulsanne Circuit のレースに優勝しよう",
          "1987 Racing Porsche AG 962c로 Le Mans Old Mulsanne Circuit에서 진행되는 레이스를 1회 승리하십시오.",
          "駕駛 1987 年份 Racing Porsche AG 962c，在 Le Mans Old Mulsanne Circuit 上贏得 1 場比賽。",
          "Vença uma corrida no Circuito Velho Mulsanne de Le Mans com o Racing Porsche AG 962c 1987.",
          "Wygraj wyścig na torze Le Mans Old Mulsanne Circuit, prowadząc Racing Porsche AG 962c z roku 1987.",
          "Выиграйте гонку на трассе Le Mans Old Mulsanne Circuit за рулем Racing Porsche AG 962c 1987 года выпуска.",
          "Vyhrajte závod na okruhu Le Mans Old Mulsanne ve voze Racing Porsche AG 962c z roku 1987.",
          "Verseny megnyerése a Le Mans Old Mulsanne Circuit pályán az 1987 Racing Porsche AG 962c volánja mögött.",
          "Win een race op het Le Mans Old Mulsanne-circuit met de 1987 Racing Porsche AG 962c."}},
  {72, {"Own any 'Unicorn' car.",
        "Own any 'Unicorn' car.",
        "Besitzen Sie ein beliebiges ''Unicorn''-Auto.",
        "Possédez n'importe quelle voiture d'exception.",
        "Ten cualquier coche unicornio en tu garaje.",
        "Ten cualquier coche unicornio en tu garaje.",
        "Possiedi una qualsiasi vettura Unicorn.",
        "いずれかのユニコーンカーを所有する",
        "유니콘 자동차를 소유하십시오.",
        "擁有任何「獨角獸」車。",
        "Tenha qualquer carro 'Unicórnio' na sua garagem.",
        "Zdobądź dowolny samochód typu Jednorożec.",
        "Получите любую машину ''Единорог''.",
        "Vlastněte libovolný vůz - jednorožec.",
        "Valamelyik 'Unikornis' autó birtoklása.",
        "Bezit een Eenhoorn-auto."}},
  {35, {"Start the game on five different days.",
        "Start the game on five different days.",
        "Starten Sie das Spiel an 5 verschiedenen Tagen.",
        "Lancez le jeu sur cinq jours différents.",
        "Inicia el juego 5 días distintos.",
        "Inicia el juego 5 días distintos.",
        "Avvia il gioco in cinque giorni diversi.",
        "5 つの異なる日にゲームを起動する",
        "5일 이상 서로 다른 날에 게임을 시작하십시오.",
        "在 5 個不同的日子啟動遊戲。",
        "Inicie o jogo em cinco dias diferentes.",
        "Uruchom grę w pięć różnych dni.",
        "Запустите игру в пять разных дней.",
        "Spusťte hru v pěti různých dnech.",
        "A játék elindítása öt különböző napon.",
        "Start het spel op vijf verschillende dagen."}},
  {37, {"Beat your best-lap ghost in Hot Lap.",
        "Beat your best-lap ghost in Hot Lap.",
        "Schlagen Sie den Geist Ihrer besten Runde im Modus ''Beste Runde''.",
        "Battez le fantôme de votre meilleur tour en mode Meilleur tour.",
        "Vence al fantasma de tu mejor vuelta en Vuelta rápida.",
        "Vence al fantasma de tu mejor vuelta en Vuelta rápida.",
        "Batti il fantasma del tuo giro migliore in Giro veloce.",
        "ホットラップで自分のベストラップのゴーストに勝つ",
        "핫 랩에서 자신의 베스트 랩 고스트를 이기십시오.",
        "在熱門賽道中擊敗自己最佳單圈的幽靈車。",
        "Derrote o fantasma da sua melhor volta no modo Volta Rápida.",
        "Pokonaj ducha swojego najlepszego okrążenia w wyścigu z czasem.",
        "Обгоните призрак своего лучшего круга в режиме ''Лучший круг''.",
        "Porazte stínový vůz svého nejlepšího kola v režimu Horké kolo.",
        "A saját legjobb köröd szellemautójának legyőzése Gyorskör módban.",
        "Versla de ghost van je beste ronde in Hot-lap."}},
  {70, {"Beat your best-lap ghost in Hot Lap on every original FM4 track.",
        "Beat your best-lap ghost in Hot Lap on every original FM4 track.",
        "Schlagen Sie den Geist Ihrer besten Runde im Modus ''Beste Runde'' auf jeder Original-Rennstrecke von FM4.",
        "Battez le fantôme de votre meilleur tour en mode Meilleur tour sur chaque piste originale de FM4.",
        "Vence al fantasma de tu mejor vuelta en Vuelta rápida en todos los circuitos originales de FM4.",
        "Vence al fantasma de tu mejor vuelta en Vuelta rápida en todos los circuitos originales de FM4.",
        "Batti il fantasma del tuo giro migliore in Giro veloce su tutti i tracciati originali di FM4.",
        "FM4 のすべてのオリジナル コースで、ホットラップの自分のベストラップのゴーストに勝つ",
        "FM4의 모든 오리지널 트랙에서 핫 랩의 자신의 베스트 랩 고스트를 이기십시오.",
        "在 FM4 的每條原創賽道上，於熱門賽道中擊敗自己最佳單圈的幽靈車。",
        "Derrote o fantasma da sua melhor volta no modo Volta Rápida em todas as pistas originais do FM4.",
        "Pokonaj ducha swojego najlepszego okrążenia w wyścigu z czasem na każdym oryginalnym torze FM4.",
        "Обгоните призрак своего лучшего круга в режиме ''Лучший круг'' на каждой оригинальной трассе FM4.",
        "Porazte stínový vůz svého nejlepšího kola v režimu Horké kolo na každé originální dráze FM4.",
        "A saját legjobb köröd szellemautójának legyőzése Gyorskör módban az FM4 minden eredeti pályáján.",
        "Versla de ghost van je beste ronde in Hot-lap op elk origineel circuit van FM4."}},
  {68, {"Finish a race or a Hot Lap lap with the keyboard or a racing wheel.",
        "Finish a race or a Hot Lap lap with the keyboard or a racing wheel.",
        "Beenden Sie ein Rennen oder eine Runde im Modus ''Beste Runde'' mit der Tastatur oder einem Lenkrad.",
        "Terminez une course ou un tour en mode Meilleur tour avec le clavier ou un volant.",
        "Termina una carrera o una vuelta en Vuelta rápida con el teclado o un volante.",
        "Termina una carrera o una vuelta en Vuelta rápida con el teclado o un volante.",
        "Completa una gara o un giro in Giro veloce con la tastiera o un volante.",
        "キーボードかハンドル型コントローラーで、レースかホットラップの 1 周を完走する",
        "키보드나 레이싱 휠로 레이스 또는 핫 랩 1랩을 완주하십시오.",
        "使用鍵盤或方向盤完成一場比賽或一圈熱門賽道。",
        "Termine uma corrida ou uma volta no modo Volta Rápida com o teclado ou um volante.",
        "Ukończ wyścig lub okrążenie w wyścigu z czasem, używając klawiatury lub kierownicy.",
        "Завершите гонку или круг в режиме ''Лучший круг'' с клавиатурой или рулем.",
        "Dokončete závod nebo kolo v režimu Horké kolo s klávesnicí nebo volantem.",
        "Egy verseny vagy egy Gyorskör kör befejezése billentyűzettel vagy kormánnyal.",
        "Voltooi een race of een ronde in Hot-lap met het toetsenbord of een stuur."}},
  {71, {"Import your career from the Xbox 360.",
        "Import your career from the Xbox 360.",
        "Importieren Sie Ihre Karriere von der Xbox 360.",
        "Importez votre carrière depuis la Xbox 360.",
        "Importa tu carrera desde la Xbox 360.",
        "Importa tu carrera desde la Xbox 360.",
        "Importa la tua carriera da Xbox 360.",
        "Xbox 360 のキャリアをインポートする",
        "Xbox 360에서 커리어를 가져오십시오.",
        "從 Xbox 360 匯入您的職業賽生涯。",
        "Importe sua carreira do Xbox 360.",
        "Importuj swoją karierę z konsoli Xbox 360.",
        "Импортируйте свою карьеру с Xbox 360.",
        "Importujte svou kariéru z konzole Xbox 360.",
        "A karrier importálása az Xbox 360-ról.",
        "Importeer je carrière van de Xbox 360."}},
  {38, {"Save a replay of one of your races.",
        "Save a replay of one of your races.",
        "Speichern Sie eine Aufzeichnung eines Ihrer Rennen.",
        "Sauvegardez la vidéo d'une de vos courses.",
        "Guarda una repetición de una de tus carreras.",
        "Guarda una repetición de una de tus carreras.",
        "Salva un replay di una delle tue gare.",
        "自分のレースのリプレイを保存する",
        "자신의 레이스 리플레이를 저장하십시오.",
        "儲存您其中一場比賽的重播影片。",
        "Salve um replay de uma das suas corridas.",
        "Zapisz powtórkę jednego ze swoich wyścigów.",
        "Сохраните повтор одной из своих гонок.",
        "Uložte záznam jednoho ze svých závodů.",
        "Egy saját versenyed visszajátszásának mentése.",
        "Sla een herhaling van een van je races op."}},
  {414, {"Win 25 races.", "Win 25 races.", "Gewinnen Sie 25 Rennen.", "Remportez 25 courses.", "Gana 25 carreras.",
         "Gana 25 carreras.", "Vinci 25 gare.", "レースで 25 回勝利する", "레이스에서 25회 승리하십시오.", "贏得 25 場比賽。",
         "Vença 25 corridas.", "Wygraj 25 wyścigów.", "Выиграйте 25 гонок.", "Vyhrajte 25 závodů.", "25 verseny megnyerése.",
         "Win 25 races."}},
  {415, {"Win 50 races.", "Win 50 races.", "Gewinnen Sie 50 Rennen.", "Remportez 50 courses.", "Gana 50 carreras.",
         "Gana 50 carreras.", "Vinci 50 gare.", "レースで 50 回勝利する", "레이스에서 50회 승리하십시오.", "贏得 50 場比賽。",
         "Vença 50 corridas.", "Wygraj 50 wyścigów.", "Выиграйте 50 гонок.", "Vyhrajte 50 závodů.", "50 verseny megnyerése.",
         "Win 50 races."}},
  {416, {"Win 100 races.", "Win 100 races.", "Gewinnen Sie 100 Rennen.", "Remportez 100 courses.", "Gana 100 carreras.",
         "Gana 100 carreras.", "Vinci 100 gare.", "レースで 100 回勝利する", "레이스에서 100회 승리하십시오.", "贏得 100 場比賽。",
         "Vença 100 corridas.", "Wygraj 100 wyścigów.", "Выиграйте 100 гонок.", "Vyhrajte 100 závodů.", "100 verseny megnyerése.",
         "Win 100 races."}},
  {20, {"Finish 10 Circuit races.", "Finish 10 Circuit races.", "Beenden Sie 10 Rundstreckenrennen.",
        "Terminez 10 courses sur circuit.", "Termina 10 carreras de circuito.", "Termina 10 carreras de circuito.",
        "Completa 10 gare su circuito.", "サーキット レースを 10 回完走する", "서킷 레이스를 10회 완주하십시오.", "完成 10 場環道賽。",
        "Complete 10 corridas de circuito.", "Ukończ 10 wyścigów na torze.", "Завершите 10 кольцевых гонок.",
        "Dokončete 10 závodů na okruhu.", "10 körverseny befejezése.", "Voltooi 10 circuitraces."}},
  {22, {"Finish 10 Point-to-Point races.", "Finish 10 Point-to-Point races.", "Beenden Sie 10 Punkt-zu-Punkt-Rennen.",
        "Terminez 10 courses par étapes.", "Termina 10 carreras de Punto a punto.", "Termina 10 carreras de Punto a punto.",
        "Completa 10 gare su percorso.", "ポイント トゥ ポイント レースを 10 回完走する", "포인트 투 포인트 레이스를 10회 완주하십시오.",
        "完成 10 場定點賽。", "Complete 10 corridas ponto a ponto.", "Ukończ 10 wyścigów z punktu A do B.",
        "Завершите 10 гонок ''от точки к точке''.", "Dokončete 10 závodů z bodu A do bodu B.", "10 szakaszverseny befejezése.",
        "Voltooi 10 punt-naar-punt-races."}},
  {23, {"Finish 10 Drag races.", "Finish 10 Drag races.", "Beenden Sie 10 Beschleunigungsrennen.",
        "Terminez 10 courses de drag.", "Termina 10 carreras de aceleración.", "Termina 10 carreras de aceleración.",
        "Completa 10 gare di accelerazione.", "ドラッグ レースを 10 回完走する", "드래그 레이스를 10회 완주하십시오.",
        "完成 10 場直線加速賽。", "Complete 10 corridas de drag.", "Ukończ 10 wyścigów równoległych.",
        "Завершите 10 дрэг-рейсингов.", "Dokončete 10 závodů dragsterů.", "10 gyorsulási verseny befejezése.",
        "Voltooi 10 dragraces."}},
  {25, {"Finish 10 Multi-Class races.", "Finish 10 Multi-Class races.", "Beenden Sie 10 mehrklassige Rennen.",
        "Terminez 10 courses multiclasses.", "Termina 10 carreras multiclase.", "Termina 10 carreras multiclase.",
        "Completa 10 gare multiclasse.", "マルチクラス レースを 10 回完走する", "멀티 클래스 레이스를 10회 완주하십시오.",
        "完成 10 場跨級賽。", "Complete 10 corridas multiclasse.", "Ukończ 10 wyścigów wieloklasowych.",
        "Завершите 10 гонок с участием машин разных классов.", "Dokončete 10 závodów různých tříd.",
        "10 többosztályú verseny befejezése.", "Voltooi 10 Multi-Class-races."}},
  // Time Attacker and Drifting Star (as
  // the game's lap-time warning words it.
  {21, {"Set 10 clean lap times in Hot Lap.",
        "Set 10 clean lap times in Hot Lap.",
        "Fahren Sie 10 saubere Rundenzeiten im Modus ''Beste Runde''.",
        "Réalisez 10 temps au tour propres en mode Meilleur tour.",
        "Marca 10 tiempos de vuelta limpios en Vuelta rápida.",
        "Marca 10 tiempos de vuelta limpios en Vuelta rápida.",
        "Registra 10 tempi sul giro puliti in Giro veloce.",
        "ホットラップでクリーンなラップタイムを 10 回記録する",
        "핫 랩에서 정정당당한 랩 타임을 10회 기록하십시오.",
        "在熱門賽道中創下 10 次乾淨的單圈時間記錄。",
        "Registre 10 tempos de volta limpos no modo Volta Rápida.",
        "Uzyskaj 10 czystych czasów okrążenia w wyścigu z czasem.",
        "Покажите 10 ''чистых'' результатов круга в режиме ''Лучший круг''.",
        "Zajeďte 10 čistých časů kola v režimu Horké kolo.",
        "10 tiszta köridő elérése Gyorskör módban.",
        "Zet 10 schone rondetijden neer in Hot-lap."}},
  {24, {"Score 5,000 drift points or more in 10 Hot Lap laps.",
        "Score 5,000 drift points or more in 10 Hot Lap laps.",
        "Erzielen Sie in 10 Runden im Modus ''Beste Runde'' jeweils 5.000 Driftpunkte oder mehr.",
        "Marquez 5 000 points drift ou plus sur 10 tours en mode Meilleur tour.",
        "Consigue 5.000 puntos de derrape o más en 10 vueltas de Vuelta rápida.",
        "Consigue 5.000 puntos de derrape o más en 10 vueltas de Vuelta rápida.",
        "Ottieni 5.000 punti sbandata o più in 10 giri di Giro veloce.",
        "ホットラップの 10 周で、それぞれ 5,000 ドリフト ポイント以上を獲得する",
        "핫 랩의 10개 랩에서 각각 5,000 드리프트 포인트 이상을 획득하십시오.",
        "在熱門賽道中的 10 個單圈，每圈獲得 5,000 以上的甩尾得分。",
        "Marque 5.000 pontos de drift ou mais em 10 voltas no modo Volta Rápida.",
        "Zdobądź co najmniej 5000 punktów za drifting na 10 okrążeniach wyścigu z czasem.",
        "Наберите 5 000 очков дрифта или больше на 10 кругах в режиме ''Лучший круг''.",
        "Získejte 5 000 bodů za drift nebo více v 10 kolech v režimu Horké kolo.",
        "Legalább 5000 drift pont szerzése 10 körben Gyorskör módban.",
        "Scoor 5.000 driftpunten of meer in 10 Hot-lap-rondes."}},
};
// clang-format on

// Each rewritten achievement and its title's row: the achievement takes the title's text, except where the
// achievement table words it its own way (below).
struct Achievement {
  uint32_t id, row;
};
constexpr Achievement kAchievements[] = {{155, 1052}, {156, 1053}, {157, 1054}, {158, 1055}, {160, 1057},
                                         {162, 1059}, {163, 1063}, {164, 1064}, {116, 72},   {138, 35},
                                         {140, 37},   {151, 70},   {149, 68},   {152, 71},   {120, 38}};

// Unicorn Hunter in the achievement table (its own quoting and words, as the game's achievement has them).
struct OwnWords {
  Language language;
  const char* text;
};
const OwnWords kUnicornAchievement[] = {{EN, "Own any \"unicorn\" car."},
                                        {DE, "Besitzen Sie ein beliebiges \"Unicorn\"-Auto."},
                                        {IT, "Possiedi una qualsiasi vettura rara."},
                                        {RU, "Получите любую машину \"единорог\"."}};

struct HashEntry {
  uint32_t row;
  uint8_t language;
  uint32_t hash;
};
const HashEntry kHashes[] = {
#include "game/offline_achievements_hashes.inc"
};

const Text* TitleOf(uint32_t row) {
  for (const Text& t : kTitles) {
    if (t.row == row) return &t;
  }
  return nullptr;
}

constexpr uint16_t KeyHash(std::string_view name) {
  uint32_t h = 0xFFFF;
  for (char c : name) {
    const char lower = (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    h ^= uint8_t(lower);
    h = ((h << 7) | (h >> 9)) & 0xFFFF;
  }
  return uint16_t(h);
}
static_assert(KeyHash("IDS_TokenCost") == 0xF915);

uint32_t Fnv1a(const std::u16string& s) {
  uint32_t h = 0x811C9DC5u;
  for (char16_t c : s) {
    for (uint8_t b : {uint8_t(c >> 8), uint8_t(c)}) h = (h ^ b) * 0x01000193u;
  }
  return h;
}

std::u16string Utf16(std::string_view s) {
  std::u16string out;
  for (size_t i = 0; i < s.size();) {
    uint32_t c = uint8_t(s[i]);
    size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    if (n > 1) c &= (0xFF >> (n + 1));
    for (size_t k = 1; k < n && i + k < s.size(); ++k) c = (c << 6) | (uint8_t(s[i + k]) & 0x3F);
    i += n;
    if (c >= 0x10000) {
      c -= 0x10000;
      out.push_back(char16_t(0xD800 | (c >> 10)));
      out.push_back(char16_t(0xDC00 | (c & 0x3FF)));
    } else {
      out.push_back(char16_t(c));
    }
  }
  return out;
}

// The rows' string keys (IDS_UnlockDescription_<row>).
std::map<uint16_t, uint32_t> BuildKeys() {
  std::map<uint16_t, uint32_t> keys;
  for (const Text& t : kTitles) keys[KeyHash("IDS_UnlockDescription_" + std::to_string(t.row))] = t.row;
  return keys;
}

std::mutex g_mutex;
std::map<uint32_t, uint32_t> g_copies;  // the game's text (guest) -> FM4ever's copy (0: left as it is)

// The console's language and country (user_language, user_country) -> the string-table language the game itself
// shows, as its resolver sub_829AD9B8 picks it at start-up (its locale table,
// then the language alone): Czech, Hungarian and Dutch by the country whatever the language, UK English and Mexican
// Spanish by the country, the rest by the language. FM4ever Setup's LANGUAGE writes one of these pairs.
Language TextLanguage(uint32_t xlanguage, uint32_t country) {
  switch (country) {
    case 23:  // Czech Republic
    case 93:  // Slovakia
      return CZ;
    case 42: return HU;  // Hungary
    case 74: return NL;  // Netherlands
    default: break;
  }
  switch (xlanguage) {
    case 1: return country == 35 ? GB : EN;  // Great Britain; other English countries read the EN strings
    case 2: return JP;
    case 3: return DE;
    case 4: return FR;
    // Spain; Mexico, Chile and Colombia are MX. Other countries go by the game region, which the SDK answers with
    // every region set: taken as the NTSC-U disc's MX (inferred, not traced).
    case 5: return country == 31 ? ES : MX;
    case 6: return IT;
    case 7: return KO;
    case 8: return CHT;
    case 9: return BR;  // any country: the game's only Portuguese
    case 11: return PL;
    case 12: return RU;
    default: return EN;  // Simplified Chinese (10) and anything else: English
  }
}

// The game's Japanese titles end "しよう" where its achievements end "する".
std::string JapaneseAchievement(std::string text) {
  constexpr std::string_view kTitleEnd = "しよう", kAchievementEnd = "する";
  if (text.size() >= kTitleEnd.size() && text.compare(text.size() - kTitleEnd.size(), kTitleEnd.size(), kTitleEnd) == 0) {
    text.replace(text.size() - kTitleEnd.size(), kTitleEnd.size(), kAchievementEnd);
  }
  return text;
}

// The game's Korean pack achievements read in the past once earned ("...했습니다.").
std::string KoreanEarned(std::string text) {
  constexpr std::string_view kAsk = "하십시오.", kDone = "했습니다.";
  if (text.size() >= kAsk.size() && text.compare(text.size() - kAsk.size(), kAsk.size(), kAsk) == 0) {
    text.replace(text.size() - kAsk.size(), kAsk.size(), kDone);
  }
  return text;
}

}  // namespace

void ApplyAchievementTexts() {
  auto* kernel = REX_KERNEL_STATE();
  if (!kernel) return;
  std::vector<rex::system::AchievementInfo> table = kernel->loaded_achievements();
  if (table.empty()) return;
  const Language language = TextLanguage(REXCVAR_GET(user_language), REXCVAR_GET(user_country));
  size_t changed = 0;
  for (rex::system::AchievementInfo& info : table) {
    for (const Achievement& a : kAchievements) {
      if (a.id != info.id) continue;
      const Text* title = TitleOf(a.row);
      if (!title) break;
      std::string text = title->text[language];
      if (a.id == 116) {
        for (const OwnWords& w : kUnicornAchievement) {
          if (w.language == language) text = w.text;
        }
      }
      if (language == JP) text = JapaneseAchievement(text);
      info.unachieved_description = text;
      // The pack's own achievements say in Korean that they were earned; the base game's do not.
      info.description = (language == KO && a.id >= 155) ? KoreanEarned(text) : text;
      ++changed;
      break;
    }
  }
  kernel->SetLoadedAchievements(std::move(table));
  REXLOG_INFO("[achievements] {} achievement texts rewritten for their offline rules", changed);
}

uint32_t ReplaceTitleText(PPCContext& ctx, uint8_t* base, uint32_t id, uint32_t text) {
  static const std::map<uint16_t, uint32_t> keys = BuildKeys();
  const auto key = keys.find(uint16_t(id));
  if (!text || key == keys.end()) return 0;
  {
    std::lock_guard lock(g_mutex);
    if (const auto it = g_copies.find(text); it != g_copies.end()) return it->second;
  }
  std::u16string found;
  for (uint32_t at = text; found.size() < 4096; at += 2) {
    const char16_t c = char16_t((base[at] << 8) | base[at + 1]);
    if (!c) break;
    found.push_back(c);
  }
  const uint32_t hash = Fnv1a(found);
  const Text* title = TitleOf(key->second);
  uint32_t copy = 0;
  for (const HashEntry& h : kHashes) {
    if (h.row != key->second || h.hash != hash || !title) continue;
    const std::u16string ours = Utf16(title->text[h.language]);
    fm4::guest::Guest g(ctx, base);
    copy = g.Call(sub_82853370, {uint32_t(ours.size() + 1) * 2});
    if (copy) {
      for (size_t i = 0; i <= ours.size(); ++i) {
        const char16_t c = i < ours.size() ? ours[i] : 0;
        base[copy + 2 * i] = uint8_t(c >> 8);
        base[copy + 2 * i + 1] = uint8_t(c);
      }
      REXLOG_INFO("[achievements] title {}: TITLE DETAILS in its offline wording (language {})", key->second,
                  h.language);
    }
    break;
  }
  std::lock_guard lock(g_mutex);
  g_copies[text] = copy;
  return copy;
}

}  // namespace fm4::offline_achievements
