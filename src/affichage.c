#define _POSIX_C_SOURCE 200809L

#include "affichage.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static volatile sig_atomic_t maj_recue = 0;
static volatile sig_atomic_t arret_affichage = 0;

static void gestionnaire_sigusr1(int sig) {
  (void)sig;
  maj_recue = 1;
}

static void gestionnaire_arret(int sig) {
  (void)sig;
  arret_affichage = 1;
}

static int installer_signaux_affichage(void) {
  struct sigaction sa;

  sa.sa_handler = gestionnaire_sigusr1;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  if (sigaction(SIGUSR1, &sa, NULL) == -1) {
    perror("sigaction SIGUSR1 affichage");
    return -1;
  }

  sa.sa_handler = gestionnaire_arret;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  if (sigaction(SIGTERM, &sa, NULL) == -1) {
    perror("sigaction SIGTERM affichage");
    return -1;
  }
  if (sigaction(SIGINT, &sa, NULL) == -1) {
    perror("sigaction SIGINT affichage");
    return -1;
  }

  return 0;
}

static char nom_zone(destination dest) {
  switch (dest) {
    case ZONE_A:
      return 'A';
    case ZONE_B:
      return 'B';
    case ZONE_C:
      return 'C';
    default:
      return '?';
  }
}

/*
 * Lit exactement 'taille' octets sur fd (gère les lectures partielles et EINTR).
 * Retourne 1 si OK, 0 si fin de fichier (EOF), -1 si erreur ou arrêt demandé.
 */
static int lire_etat_fifo(int fd, etat_centre *etat) {
  char *ptr = (char *)etat;
  size_t total_lu = 0;
  size_t a_lire = sizeof(*etat);

  while (total_lu < a_lire) {
    if (arret_affichage && total_lu == 0) {
      return -1;
    }

    ssize_t n = read(fd, ptr + total_lu, a_lire - total_lu);
    if (n == 0) {
      return 0; /* EOF : le processus TRI a fermé le pipe nommé */
    }
    if (n == -1) {
      if (errno == EINTR) {
        if (arret_affichage && total_lu == 0) {
          return -1;
        }
        continue;
      }
      perror("read FIFO_TRI_AFFICHAGE");
      return -1;
    }
    total_lu += (size_t)n;
  }

  return 1;
}

void afficher_etat_console(const etat_centre *etat) {
  printf("\n========== ETAT DU CENTRE DE TRI ==========\n");
  printf("Colis traites : %zu / %d | Poids total : %.2f kg\n",
         etat->nb_colis_total, OBJECTIF_COLIS, etat->poids_total);
  printf("  Zone A : %zu colis (%.2f kg)\n", etat->zones[ZONE_A].nb_colis,
         etat->zones[ZONE_A].poids_total);
  printf("  Zone B : %zu colis (%.2f kg)\n", etat->zones[ZONE_B].nb_colis,
         etat->zones[ZONE_B].poids_total);
  printf("  Zone C : %zu colis (%.2f kg)\n", etat->zones[ZONE_C].nb_colis,
         etat->zones[ZONE_C].poids_total);

  if (etat->a_un_colis) {
    printf("Dernier colis : ID=%s | Destination=%c | Poids=%.2f kg\n",
           etat->dernier_colis.id, nom_zone(etat->dernier_colis.dest),
           etat->dernier_colis.poids);
  } else {
    printf("Dernier colis : aucun\n");
  }

  if (etat->objectif_atteint) {
    printf(">>> OBJECTIF DE %d COLIS ATTEINT : ARRET AUTOMATIQUE <<<\n",
           OBJECTIF_COLIS);
  } else if (etat->fin_simulation) {
    printf(">>> FIN DE SIMULATION DEMANDEE <<<\n");
  }
  printf("===========================================\n");
  fflush(stdout);
}

static void journaliser_colis(FILE *journal, const etat_centre *etat) {
  if (journal == NULL || !etat->nouveau_colis) {
    return;
  }

  fprintf(journal, "COLIS id=%s dest=%c poids=%.2f total=%zu/%d\n",
          etat->dernier_colis.id, nom_zone(etat->dernier_colis.dest),
          etat->dernier_colis.poids, etat->nb_colis_total, OBJECTIF_COLIS);
  fflush(journal);
}

int lancer_processus_affichage(void) {
  if (installer_signaux_affichage() == -1) {
    return EXIT_FAILURE;
  }

  int fd_fifo = -1;
  while (fd_fifo == -1) {
    fd_fifo = open(FIFO_TRI_AFFICHAGE, O_RDONLY);
    if (fd_fifo == -1) {
      if (errno == EINTR && !arret_affichage) {
        continue;
      }
      perror("open FIFO_TRI_AFFICHAGE (affichage)");
      return EXIT_FAILURE;
    }
  }

  FILE *journal = fopen(FICHIER_JOURNAL, "a");
  if (journal == NULL) {
    perror("fopen journal");
    close(fd_fifo);
    return EXIT_FAILURE;
  }

  fprintf(journal, "--- Nouvelle session de tri ---\n");
  fflush(journal);

  etat_centre etat;
  int res;
  while ((res = lire_etat_fifo(fd_fifo, &etat)) == 1) {
    maj_recue = 0;
    journaliser_colis(journal, &etat);
    afficher_etat_console(&etat);
  }

  fclose(journal);
  close(fd_fifo);
  return EXIT_SUCCESS;
}
