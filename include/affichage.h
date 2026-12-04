#pragma once

#include "colis.h"

/* Point d'entrée du processus affichage (appelé après fork dans main). */
int lancer_processus_affichage(void);

/* Affiche l'état courant du centre dans la console. */
void afficher_etat_console(const etat_centre *etat);
