#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "main.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "affichage.h"
#include "colis.h"
#include "tri.h"

static volatile sig_atomic_t etat_affiche = 0;
static volatile sig_atomic_t arret_par_tri = 0;
static volatile sig_atomic_t arret_externe = 0;
static volatile sig_atomic_t arret_main = 0;

static void gestionnaire_sigusr1_main(int sig) {
  (void)sig;
  etat_affiche = 1;
}

static void gestionnaire_sigusr2_main(int sig) {
  (void)sig;
  arret_par_tri = 1;
  arret_main = 1;
}

static void gestionnaire_sigterm_main(int sig) {
  (void)sig;
  arret_main = 1;
}

static void gestionnaire_sigint_main(int sig) {
  (void)sig;
  arret_externe = 1;
  arret_main = 1;
}

int installer_signaux_main(void) {
  struct sigaction sa;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;

  sa.sa_handler = gestionnaire_sigusr1_main;
  if (sigaction(SIGUSR1, &sa, NULL) == -1) {
    perror("sigaction SIGUSR1 main");
    return -1;
  }

  sa.sa_handler = gestionnaire_sigusr2_main;
  if (sigaction(SIGUSR2, &sa, NULL) == -1) {
    perror("sigaction SIGUSR2 main");
    return -1;
  }

  sa.sa_handler = gestionnaire_sigterm_main;
  if (sigaction(SIGTERM, &sa, NULL) == -1) {
    perror("sigaction SIGTERM main");
    return -1;
  }

  sa.sa_handler = gestionnaire_sigint_main;
  if (sigaction(SIGINT, &sa, NULL) == -1) {
    perror("sigaction SIGINT main");
    return -1;
  }

  sa.sa_handler = SIG_IGN;
  if (sigaction(SIGPIPE, &sa, NULL) == -1) {
    perror("sigaction SIGPIPE main");
    return -1;
  }

  return 0;
}

statut_lecture_ligne lire_ligne_fd(int fd, char *buffer, size_t taille_max) {
  size_t i = 0;
  bool trop_longue = false;
  char c;

  if (taille_max == 0) {
    return LIGNE_ERREUR;
  }

  for (;;) {
    ssize_t n = read(fd, &c, 1);
    if (n == 1) {
      if (c == '\r') {
        continue;
      }
      if (c == '\n') {
        break;
      }
      if (i < taille_max - 1) {
        buffer[i++] = c;
      } else {
        trop_longue = true;
      }
    } else if (n == 0) {
      if (i == 0 && !trop_longue) {
        return LIGNE_EOF;
      }
      break;
    } else {
      if (errno == EINTR) {
        return LIGNE_INTERROMPUE;
      }
      perror("read");
      return LIGNE_ERREUR;
    }
  }

  buffer[i] = '\0';
  return trop_longue ? LIGNE_TROP_LONGUE : LIGNE_OK;
}

static int ecrire_ligne_fifo(int fd, const char *ligne) {
  char paquet[TAILLE_LIGNE + 1];
  memset(paquet, 0, sizeof(paquet));
  int len = snprintf(paquet, sizeof(paquet), "%s\n", ligne);
  if (len < 0 || (size_t)len >= sizeof(paquet)) {
    fprintf(stderr, "[Main] Ligne trop longue, ignoree.\n");
    return -1;
  }

  size_t total = 0;
  size_t a_ecrire = (size_t)len;
  while (total < a_ecrire) {
    ssize_t n = write(fd, paquet + total, a_ecrire - total);
    if (n == -1) {
      if (errno == EINTR && !arret_main) {
        continue;
      }
      return -1;
    }
    total += (size_t)n;
  }
  return 0;
}

void boucle_commandes_main(int fd_fifo_tri) {
  char ligne[TAILLE_LIGNE];
  sigset_t mask_bloque;
  sigset_t mask_ancien;
  sigset_t mask_unblocked;

  sigemptyset(&mask_bloque);
  sigaddset(&mask_bloque, SIGUSR1);
  sigaddset(&mask_bloque, SIGUSR2);
  sigaddset(&mask_bloque, SIGTERM);
  sigaddset(&mask_bloque, SIGINT);

  if (sigprocmask(SIG_BLOCK, &mask_bloque, &mask_ancien) == -1) {
    perror("sigprocmask SIG_BLOCK main");
    return;
  }
  mask_unblocked = mask_ancien;
  sigdelset(&mask_unblocked, SIGUSR1);
  sigdelset(&mask_unblocked, SIGUSR2);
  sigdelset(&mask_unblocked, SIGTERM);
  sigdelset(&mask_unblocked, SIGINT);

  printf("Centre de tri demarre (objectif : %d colis).\n", OBJECTIF_COLIS);
  printf("Commandes disponibles :\n");
  printf("  COLIS <id> <A|B|C> <poids>\n");
  printf("  ETAT\n");
  printf("  QUIT\n");
  fflush(stdout);

  while (!arret_main) {
    printf("> ");
    fflush(stdout);

    int ready;
    do {
      fd_set rfds;
      FD_ZERO(&rfds);
      FD_SET(STDIN_FILENO, &rfds);
      ready = pselect(STDIN_FILENO + 1, &rfds, NULL, NULL, NULL, &mask_unblocked);
    } while (ready == -1 && errno == EINTR && !arret_main);

    if (arret_main || ready <= 0) {
      break;
    }

    statut_lecture_ligne st = lire_ligne_fd(STDIN_FILENO, ligne, sizeof(ligne));
    if (st == LIGNE_INTERROMPUE || st == LIGNE_ERREUR) {
      break;
    }
    if (st == LIGNE_EOF) {
      ecrire_ligne_fifo(fd_fifo_tri, "QUIT");
      break;
    }
    if (st == LIGNE_TROP_LONGUE) {
      fprintf(stderr, "[Main] Ligne trop longue, ignoree.\n");
      continue;
    }
    if (ligne[0] == '\0') {
      continue;
    }

    type_commande cmd = analyser_commande(ligne, NULL);
    if (cmd == CMD_ETAT) {
      etat_affiche = 0;
      if (ecrire_ligne_fifo(fd_fifo_tri, ligne) == -1) {
        break;
      }
      while (!etat_affiche && !arret_main) {
        sigsuspend(&mask_unblocked);
      }
    } else if (cmd == CMD_QUIT) {
      if (ecrire_ligne_fifo(fd_fifo_tri, ligne) == 0) {
        while (!arret_main) {
          sigsuspend(&mask_unblocked);
        }
      }
      break;
    } else {
      if (ecrire_ligne_fifo(fd_fifo_tri, ligne) == -1) {
        break;
      }
    }
  }

  sigprocmask(SIG_SETMASK, &mask_ancien, NULL);
}

static void attendre_enfant(pid_t pid) {
  while (waitpid(pid, NULL, 0) == -1 && errno == EINTR) {
  }
}

static void nettoyer_fifos(void) {
  unlink(FIFO_MAIN_TRI);
  unlink(FIFO_TRI_AFFICHAGE);
}

int main(void) {
  if (installer_signaux_main() == -1) {
    return EXIT_FAILURE;
  }

  nettoyer_fifos();
  if (mkfifo(FIFO_MAIN_TRI, 0666) == -1 && errno != EEXIST) {
    perror("mkfifo FIFO_MAIN_TRI");
    return EXIT_FAILURE;
  }
  if (mkfifo(FIFO_TRI_AFFICHAGE, 0666) == -1 && errno != EEXIST) {
    perror("mkfifo FIFO_TRI_AFFICHAGE");
    unlink(FIFO_MAIN_TRI);
    return EXIT_FAILURE;
  }

  pid_t pid_main = getpid();

  fflush(stdout);
  pid_t pid_affichage = fork();
  if (pid_affichage == -1) {
    perror("fork affichage");
    nettoyer_fifos();
    return EXIT_FAILURE;
  }
  if (pid_affichage == 0) {
    exit(lancer_processus_affichage());
  }

  fflush(stdout);
  pid_t pid_tri = fork();
  if (pid_tri == -1) {
    perror("fork tri");
    kill(pid_affichage, SIGTERM);
    attendre_enfant(pid_affichage);
    nettoyer_fifos();
    return EXIT_FAILURE;
  }
  if (pid_tri == 0) {
    exit(lancer_processus_tri(pid_main, pid_affichage));
  }

  int fd_fifo_tri = open(FIFO_MAIN_TRI, O_WRONLY);
  if (fd_fifo_tri == -1) {
    perror("open FIFO_MAIN_TRI (main)");
    kill(pid_tri, SIGTERM);
    kill(pid_affichage, SIGTERM);
    attendre_enfant(pid_tri);
    attendre_enfant(pid_affichage);
    nettoyer_fifos();
    return EXIT_FAILURE;
  }

  boucle_commandes_main(fd_fifo_tri);
  close(fd_fifo_tri);

  if (arret_externe && !arret_par_tri) {
    kill(pid_tri, SIGTERM);
  }

  attendre_enfant(pid_tri);
  attendre_enfant(pid_affichage);

  nettoyer_fifos();
  printf("Fermeture propre du centre de tri.\n");
  return EXIT_SUCCESS;
}
