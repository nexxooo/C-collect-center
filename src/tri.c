#define _POSIX_C_SOURCE 200809L

#include "tri.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "main.h"

static volatile sig_atomic_t arret_tri = 0;

static void gestionnaire_arret_tri(int sig) {
  (void)sig;
  arret_tri = 1;
}

static int installer_signaux_tri(void) {
  struct sigaction sa;
  sa.sa_handler = gestionnaire_arret_tri;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0; /* Pas de SA_RESTART pour interrompre read() sur le FIFO */

  if (sigaction(SIGUSR1, &sa, NULL) == -1) {
    perror("sigaction SIGUSR1 tri");
    return -1;
  }
  if (sigaction(SIGTERM, &sa, NULL) == -1) {
    perror("sigaction SIGTERM tri");
    return -1;
  }
  if (sigaction(SIGINT, &sa, NULL) == -1) {
    perror("sigaction SIGINT tri");
    return -1;
  }
  return 0;
}

/*
 * Écrit exactement 'taille' octets sur fd.
 * Retourne 0 si succès, -1 sinon.
 */
static int ecrire_complet(int fd, const void *buf, size_t taille) {
  const char *ptr = (const char *)buf;
  size_t total_ecrit = 0;

  while (total_ecrit < taille) {
    ssize_t n = write(fd, ptr + total_ecrit, taille - total_ecrit);
    if (n == -1) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    total_ecrit += (size_t)n;
  }
  return 0;
}

/*
 * Lit exactement 'taille' octets sur fd.
 * Retourne 1 si OK, 0 si EOF, -1 si erreur.
 */
static int lire_complet(int fd, void *buf, size_t taille) {
  char *ptr = (char *)buf;
  size_t total_lu = 0;

  while (total_lu < taille) {
    ssize_t n = read(fd, ptr + total_lu, taille - total_lu);
    if (n == 0) {
      return 0;
    }
    if (n == -1) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    total_lu += (size_t)n;
  }
  return 1;
}

char destination_vers_char(destination dest) {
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

bool char_vers_destination(char c, destination *out_dest) {
  if (out_dest == NULL) {
    return false;
  }
  switch (c) {
    case 'A':
      *out_dest = ZONE_A;
      return true;
    case 'B':
      *out_dest = ZONE_B;
      return true;
    case 'C':
      *out_dest = ZONE_C;
      return true;
    default:
      return false;
  }
}

type_commande analyser_commande(const char *ligne, colis *out_colis) {
  char mot_cmd[32];
  char extra[8];

  if (ligne == NULL) {
    return CMD_INVALIDE;
  }

  if (sscanf(ligne, "%31s", mot_cmd) != 1) {
    return CMD_INVALIDE;
  }

  if (strcmp(mot_cmd, "QUIT") == 0) {
    if (sscanf(ligne, "%31s %7s", mot_cmd, extra) == 1) {
      return CMD_QUIT;
    }
    return CMD_INVALIDE;
  }

  if (strcmp(mot_cmd, "ETAT") == 0) {
    if (sscanf(ligne, "%31s %7s", mot_cmd, extra) == 1) {
      return CMD_ETAT;
    }
    return CMD_INVALIDE;
  }

  if (strcmp(mot_cmd, "COLIS") == 0) {
    char id_buf[TAILLE_ID];
    char dest_buf[8];
    float poids = 0.0f;

    int nb_champs =
        sscanf(ligne, "%31s %31s %7s %f %7s", mot_cmd, id_buf, dest_buf, &poids, extra);
    if (nb_champs != 4) {
      return CMD_INVALIDE;
    }

    destination dest;
    if (strlen(id_buf) == 0 || strlen(dest_buf) != 1 ||
        !char_vers_destination(dest_buf[0], &dest)) {
      return CMD_INVALIDE;
    }

    if (!isfinite(poids) || poids <= 0.0f) {
      return CMD_INVALIDE;
    }

    if (out_colis != NULL) {
      snprintf(out_colis->id, sizeof(out_colis->id), "%s", id_buf);
      out_colis->dest = dest;
      out_colis->poids = poids;
    }
    return CMD_COLIS;
  }

  return CMD_INVALIDE;
}

/*
 * Thread "Tri & Routage" :
 * Lit les commandes transmises par le thread Main via pipe_routage,
 * valide chaque colis et le transmet au pipe anonyme de sa zone.
 */
void *thread_tri_routage(void *arg) {
  contexte_tri *ctx = (contexte_tri *)arg;
  char ligne[TAILLE_LIGNE];

  while (lire_complet(ctx->pipe_routage[0], ligne, sizeof(ligne)) == 1) {
    colis c;
    if (analyser_commande(ligne, &c) == CMD_COLIS) {
      if (ecrire_complet(ctx->pipes_zones[c.dest][1], &c, sizeof(c)) == -1) {
        perror("write pipe zone");
        break;
      }
    } else {
      fprintf(stderr,
              "[Tri] Commande invalide : \"%s\" (attendu : COLIS <id> <A|B|C> <poids>)\n",
              ligne);
    }
  }

  close(ctx->pipe_routage[0]);
  for (int i = 0; i < NB_ZONES; i++) {
    close(ctx->pipes_zones[i][1]);
  }
  return NULL;
}

/*
 * Threads "Zone A", "Zone B" et "Zone C" :
 * Chaque thread reçoit ses colis de façon indépendante, met à jour
 * ses statistiques locales et les envoie au thread Supervision via un
 * pipe anonyme partagé (protégé par mutex).
 */
void *thread_zone(void *arg) {
  arg_zone *az = (arg_zone *)arg;
  contexte_tri *ctx = az->ctx;
  destination zone = az->zone;

  statzone ma_stat = {.nb_colis = 0, .poids_total = 0.0f};
  colis c;

  while (lire_complet(ctx->pipes_zones[zone][0], &c, sizeof(c)) == 1) {
    ma_stat.nb_colis++;
    ma_stat.poids_total += c.poids;

    info_zone info = {
        .est_demande_etat = false,
        .zone = zone,
        .dernier_colis = c,
        .stats = ma_stat,
    };

    pthread_mutex_lock(&ctx->mutex_supervision);
    ecrire_complet(ctx->pipe_supervision[1], &info, sizeof(info));
    pthread_mutex_unlock(&ctx->mutex_supervision);
  }

  close(ctx->pipes_zones[zone][0]);
  return NULL;
}

static void envoyer_etat_affichage(contexte_tri *ctx) {
  if (ecrire_complet(ctx->fd_fifo_affichage, &ctx->etat, sizeof(ctx->etat)) == 0) {
    if (ctx->pid_affichage > 0) {
      kill(ctx->pid_affichage, SIGUSR1);
    }
  }
}

/*
 * Thread "Supervision" :
 * Agrège les informations des 3 zones, vérifie l'objectif de 20 colis,
 * envoie l'état courant au processus affichage et signale le thread Main.
 */
void *thread_supervision(void *arg) {
  contexte_tri *ctx = (contexte_tri *)arg;
  info_zone info;

  while (lire_complet(ctx->pipe_supervision[0], &info, sizeof(info)) == 1) {
    if (info.est_demande_etat) {
      ctx->etat.nouveau_colis = false;
      envoyer_etat_affichage(ctx);
      continue;
    }

    if (ctx->etat.objectif_atteint) {
      continue;
    }

    ctx->etat.zones[info.zone] = info.stats;
    ctx->etat.nb_colis_total++;
    ctx->etat.poids_total += info.dernier_colis.poids;
    ctx->etat.a_un_colis = true;
    ctx->etat.dernier_colis = info.dernier_colis;
    ctx->etat.nouveau_colis = true;

    if (ctx->etat.nb_colis_total >= OBJECTIF_COLIS) {
      ctx->etat.objectif_atteint = true;
      ctx->etat.fin_simulation = true;
    }

    envoyer_etat_affichage(ctx);

    if (ctx->etat.objectif_atteint) {
      pthread_kill(ctx->th_main, SIGUSR1);
      if (ctx->pid_main > 0) {
        kill(ctx->pid_main, SIGUSR1);
      }
    }
  }

  /* Si l'arrêt vient de QUIT avant les 20 colis, on envoie le bilan final */
  if (!ctx->etat.fin_simulation) {
    ctx->etat.fin_simulation = true;
    ctx->etat.nouveau_colis = false;
    envoyer_etat_affichage(ctx);
  }

  close(ctx->pipe_supervision[0]);
  close(ctx->fd_fifo_affichage);
  return NULL;
}

static void demander_etat_supervision(contexte_tri *ctx) {
  info_zone req = {0};
  req.est_demande_etat = true;

  pthread_mutex_lock(&ctx->mutex_supervision);
  ecrire_complet(ctx->pipe_supervision[1], &req, sizeof(req));
  pthread_mutex_unlock(&ctx->mutex_supervision);
}

int lancer_processus_tri(pid_t pid_main, pid_t pid_affichage) {
  if (installer_signaux_tri() == -1) {
    return EXIT_FAILURE;
  }

  contexte_tri ctx = {0};
  ctx.pid_main = pid_main;
  ctx.pid_affichage = pid_affichage;
  ctx.th_main = pthread_self();

  if (pthread_mutex_init(&ctx.mutex_supervision, NULL) != 0) {
    perror("pthread_mutex_init");
    return EXIT_FAILURE;
  }

  /* Ouverture des pipes nommés (dans le même ordre complémentaire que main/affichage) */
  ctx.fd_fifo_main = open(FIFO_MAIN_TRI, O_RDONLY);
  if (ctx.fd_fifo_main == -1) {
    perror("open FIFO_MAIN_TRI (tri)");
    pthread_mutex_destroy(&ctx.mutex_supervision);
    return EXIT_FAILURE;
  }

  ctx.fd_fifo_affichage = open(FIFO_TRI_AFFICHAGE, O_WRONLY);
  if (ctx.fd_fifo_affichage == -1) {
    perror("open FIFO_TRI_AFFICHAGE (tri)");
    close(ctx.fd_fifo_main);
    pthread_mutex_destroy(&ctx.mutex_supervision);
    return EXIT_FAILURE;
  }

  /* Création des pipes anonymes */
  if (pipe(ctx.pipe_routage) == -1 || pipe(ctx.pipe_supervision) == -1) {
    perror("pipe");
    close(ctx.fd_fifo_main);
    close(ctx.fd_fifo_affichage);
    pthread_mutex_destroy(&ctx.mutex_supervision);
    return EXIT_FAILURE;
  }
  for (int i = 0; i < NB_ZONES; i++) {
    if (pipe(ctx.pipes_zones[i]) == -1) {
      perror("pipe zone");
      return EXIT_FAILURE;
    }
  }

  /* Lancement des 5 threads secondaires (+ le thread courant = 6 threads) */
  if (pthread_create(&ctx.th_routage, NULL, thread_tri_routage, &ctx) != 0) {
    perror("pthread_create routage");
    return EXIT_FAILURE;
  }

  arg_zone args_zones[NB_ZONES];
  for (int i = 0; i < NB_ZONES; i++) {
    args_zones[i].ctx = &ctx;
    args_zones[i].zone = (destination)i;
    if (pthread_create(&ctx.th_zones[i], NULL, thread_zone, &args_zones[i]) != 0) {
      perror("pthread_create zone");
      return EXIT_FAILURE;
    }
  }

  if (pthread_create(&ctx.th_supervision, NULL, thread_supervision, &ctx) != 0) {
    perror("pthread_create supervision");
    return EXIT_FAILURE;
  }

  /* Boucle du thread Main de TRI : lit les commandes depuis FIFO_MAIN_TRI */
  char ligne[TAILLE_LIGNE];
  while (!arret_tri) {
    int n = lire_ligne_fd(ctx.fd_fifo_main, ligne, sizeof(ligne));
    if (n <= 0) {
      break; /* EOF ou interruption par signal (20 colis atteints / SIGTERM) */
    }

    type_commande cmd = analyser_commande(ligne, NULL);
    if (cmd == CMD_QUIT) {
      break;
    } else if (cmd == CMD_ETAT) {
      demander_etat_supervision(&ctx);
    } else {
      /* On transmet la ligne brute à Tri & Routage qui la validera */
      char paquet[TAILLE_LIGNE] = {0};
      snprintf(paquet, sizeof(paquet), "%s", ligne);
      ecrire_complet(ctx.pipe_routage[1], paquet, sizeof(paquet));
    }
  }

  /* Arrêt ordonné en cascade des pipes et attente de tous les threads */
  close(ctx.fd_fifo_main);
  close(ctx.pipe_routage[1]);

  pthread_join(ctx.th_routage, NULL);
  for (int i = 0; i < NB_ZONES; i++) {
    pthread_join(ctx.th_zones[i], NULL);
  }

  close(ctx.pipe_supervision[1]);
  pthread_join(ctx.th_supervision, NULL);

  pthread_mutex_destroy(&ctx.mutex_supervision);
  return EXIT_SUCCESS;
}
