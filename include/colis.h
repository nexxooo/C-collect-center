#ifndef COLIS_H
#define COLIS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#define NB_ZONES 3
#define OBJECTIF_COLIS 20
#define TAILLE_ID 32
#define TAILLE_LIGNE 256

#define FIFO_MAIN_TRI "/tmp/sae_fifo_main_tri"
#define FIFO_TRI_AFFICHAGE "/tmp/sae_fifo_tri_affichage"
#define FICHIER_JOURNAL "journal_colis.log"

typedef enum destination {
  ZONE_A = 0,
  ZONE_B = 1,
  ZONE_C = 2
} destination;

typedef enum type_commande {
  CMD_INVALIDE = 0,
  CMD_COLIS,
  CMD_ETAT,
  CMD_QUIT
} type_commande;

typedef struct colis {
  char id[TAILLE_ID];
  destination dest;
  float poids;
} colis;

typedef struct statzone {
  size_t nb_colis;
  float poids_total;
} statzone;

typedef struct info_zone {
  bool est_demande_etat;
  destination zone;
  colis dernier_colis;
  statzone stats;
} info_zone;

typedef struct etat_centre {
  size_t nb_colis_total;
  float poids_total;
  statzone zones[NB_ZONES];
  bool a_un_colis;
  colis dernier_colis;
  bool nouveau_colis;
  bool objectif_atteint;
  bool fin_simulation;
  bool est_reponse_etat;
  pid_t pid_tri;
} etat_centre;

#endif
