# The trophies' words in each language of TROPHY.TRP (ports/tools/trophy_pack.py --texts reads this):
# id -> (name, detail), by the pack's language file (TROP.SFM US English, _03 Spanish, _07 Portuguese,
# _17 Brazilian Portuguese, _18 UK English)
EN = {
    0: ("Completionist Hero", "Earn all trophies"),
    1: ("The Battle for Survival Begins!", "Win your first Arcade match"),
    2: ("Exit, Stage Left", "Pull off a Snapback"),
    3: ("Heroes Never Give Up", "Use a Continue for the first time"),
    4: ("A Whole New World of Pain", "Pull off an Air Rave"),
    5: ("Raider of the Lost Ruins", "Play a game as Shuma-Gorath from MARVEL Super Heroes"),
    6: ("Two Fists are Better than One", "Perform a Duo Hyper Combo for the first time"),
    7: ("You Just Sit Back and Relax", "Eliminate all opponents without switching to your Assists"),
    8: ("Bosom Buddies", "Call an Assist"),
    9: ("Keep Your Day Job!", "Pull off Dan's secret entrance"),
    10: ("Teamwork Makes the Dream Hurt", "Combo off an Assist launcher"),
    11: ("Galactic Smasher", "Pull off a Team Hyper Combo"),
    12: ("A Duo of True Blue Hadokens", "Defeat the opposing team with a Double Shinku Hadoken"),
    13: ("Push It to the Limit", "Achieve a 50-hit combo"),
    14: ("I Wanna Take You for a Ride", "Complete Marvel vs. Capcom 2: New Age of Heroes"),
    15: ("Give 'Em the Ol' One-Two", "Deal simultaneous damage to active and reserve characters"),
    16: ("Hyper Combo Finish", "KO an opponent with a Hyper Combo"),
    17: ("Monumental in the Multiverse", "Complete the game with every character on the roster"),
    18: ("Master of the Universe", "Unlock everything from SECRET FACTOR"),
}
ES = {
    0: ("Héroe Completista", "Consigue todos los trofeos"),
    1: ("¡La batalla por la supervivencia ha comenzado!", "Gana tu primera partida de arcade"),
    2: ("Salida por la izquierda", "Realiza un Snapback"),
    3: ("Héroes Nunca Desisten", "Usa un Continue por primera vez"),
    4: ("Un Nuevo Mundo de Dolor", "Realiza un Rave aéreo"),
    5: ("Saqueador de las Ruinas Perdidas", "Juega como Shuma-Gorath de MARVEL Super Heroes"),
    6: ("Dos Puños son Mejor que Uno", "Realiza un Hyper Combo doble por primera vez"),
    7: ("Siéntate y Relájate", "Elimina a todos los oponentes sin cambiar a tus Assists"),
    8: ("Amigos Íntimos", "Llama a tu Assist"),
    9: ("Quédate con tu Trabajo Actual", "Descubre la entrada secreta de Dan"),
    10: ("Trabajo en equipo, sueño dolorido", "Realiza un combo a partir de un lanzador de Assist"),
    11: ("Destructor Galáctico", "Realiza un Hyper Combo de equipo"),
    12: ("Un Par de Hadokens azules", "Derrota al equipo rival con un Double Shinku Hadoken"),
    13: ("Al Límite", "Consigue un combo de 50 golpes"),
    14: ("Quiero Llevarte de Paseo", "Completa Marvel vs. Capcom 2: New Age of Heroes"),
    15: ("Dales a Derecha e Izquierda", "Provoca daño a la vez a personajes activos y de reserva"),
    16: ("Finalización Hyper", "Noquea a un rival con un Hyper Combo"),
    17: ("Monumental en el Multiverso", "Completa el juego con todos los personajes"),
    18: ("Amo del Universo", "Desbloquea todo el contenido de SECRET FACTOR"),
}
PT = {
    0: ("Herói Colecionista", "Conquiste todos os troféus"),
    1: ("A batalha pela sobrevivência começou!", "Ganhe sua primeira luta no modo Arcade"),
    2: ("Saída à esquerda do cenário", "Realize um Snapback"),
    3: ("Heróis Nunca Desistem", "Use um Continue pela primeira vez"),
    4: ("Um Mundo Doloroso", "Realize um combo aéreo"),
    5: ("Saqueador das Ruínas Perdidas", "Jogue como Shuma-Gorath de MARVEL Super Heroes"),
    6: ("Dois Punhos Batem Melhor que Um", "Realize um Hyper Combo Duplo pela primeira vez"),
    7: ("Senta aí e Relaxa", "Elimine todos os oponentes sem trocar para os seus Assists"),
    8: ("Amigos do Peito", "Chame um Assist"),
    9: ("Continue no seu trabalho diurno!", "Realize a entrada secreta do Dan"),
    10: ("A união faz a dor", "Faça um combo a partir do launcher de um Assist"),
    11: ("Destruidor Galáctico", "Realize um Hyper Combo de equipa"),
    12: ("Um Par de Hadokens Azuis", "Derrote a equipa inimiga com um Shinku Hadoken duplo"),
    13: ("Até a Falha", "Alcance um combo de 50 golpes"),
    14: ("Quero te Levar para Dar uma Voltinha", "Conclua Marvel vs. Capcom 2: New Age of Heroes"),
    15: ("Use os Dois Punhos", "Cause dano simultâneo aos personagens ativo e de reserva"),
    16: ("Finalização Hyper", "Derrote um oponente com um Hyper Combo"),
    17: ("Monumental no Multiverso", "Conclua o jogo com todos os personagens"),
    18: ("Mestre do Universo", "Desbloqueie todo o conteúdo do SECRET FACTOR"),
}
BR = dict(PT)
BR.update({
    9: ("Continue no CLT!", "Realize a entrada secreta do Dan"),
    11: ("Destruidor Galático", "Realize um Hyper Combo de equipe"),
    12: ("Um Par de Hadokens Azuis", "Derrote a equipe inimiga com um Shinku Hadoken duplo"),
    16: ("Finalização Hyper", "Nocauteie um oponente com um Hyper Combo"),
})
TEXTS = {"TROP.SFM": EN, "TROP_03.SFM": ES, "TROP_07.SFM": PT, "TROP_17.SFM": BR, "TROP_18.SFM": EN}

# the game's own words in each language file (title-detail)
DETAIL = {
    "TROP.SFM": "Assemble a team of fighters from different worlds and take on rivals in fast, frantic tag battles. "
                "Master assists, chain devastating combos, and inscribe your name into the pages of history!",
    "TROP_03.SFM": "Reúne un equipo de luchadores de distintos mundos y enfréntate a tus rivales en combates por "
                   "relevos rápidos y frenéticos. ¡Domina las asistencias, encadena combos devastadores y escribe tu "
                   "nombre en las páginas de la historia!",
    "TROP_07.SFM": "Reúna uma equipa de lutadores de mundos diferentes e enfrente rivais em combates de equipa "
                   "rápidos e frenéticos. Domine as assistências, encadeie combos devastadores e escreva o seu nome "
                   "nas páginas da história!",
    "TROP_17.SFM": "Monte uma equipe de lutadores de mundos diferentes e enfrente rivais em batalhas de equipe "
                   "rápidas e frenéticas. Domine as assistências, encadeie combos devastadores e escreva seu nome nas "
                   "páginas da história!",
}
DETAIL["TROP_18.SFM"] = DETAIL["TROP.SFM"]
