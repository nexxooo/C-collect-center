#pragma once

#include <pthread.h>
#include <stdbool.h>
#include <sys/types.h>

#include "colis.h"

/*
 * Contexte partagé entre les 6 threads du processus TRI :
 * - Thread Main (thread principal du processus)
 * - Thread Tri & Routage
 * - 3 Threads Zone (A, B, C)
 * - Thread Supervision
 */
typedef struct contexte_tri {
  int fd_fifo_main;
  int fd_fifo_affichage;

  int pipe_routage[2];            /* Main -> Tri & Routage */
  int pipes_zones[NB_ZONES][2];   /* Tri & Routage -> Zone A, B, C */
  int pipe_supervision[2];        /* Zones A, B, C -> Supervision */

  /*
   * Mutex protégeant les écritures concurrentes des 3 zones
   * (et du thread Main pour ETAT) dans pipe_supervision.
   */
  pthread_mutex_t mutex_supervision;

  etat_centre etat;

  pthread_t th_main;
  pthread_t th_routage;
  pthread_t th_zones[NB_ZONES];
  pthread_t th_supervision;

  pid_t pid_main;
  pid_t pid_affichage;
} contexte_tri;

typedef struct arg_zone {
  contexte_tri *ctx;
  destination zone;
} arg_zone;

/* Point d'entrée du processus TRI (appelé après fork dans main). */
int lancer_processus_tri(pid_t pid_main, pid_t pid_affichage);

/* Fonctions exécutées par les threads secondaires du processus TRI. */
void *thread_tri_routage(void *arg);
void *thread_zone(void *arg);
void *thread_supervision(void *arg);

/* Outils d'analyse et de validation des commandes et colis. */
char destination_vers_char(destination dest);
bool char_vers_destination(char c, destination *out_dest);
type_commande analyser_commande(const char *ligne, colis *out_colis);
