// session.js - ParkSystem : utilisateur connecte et en-tete commun a toutes les pages
// A charger sur chaque page, apres config.js.
//
// Ce fichier s'occupe de trois choses :
//   1) savoir qui est connecte (le jeton donne par le service des droits)
//   2) mettre a jour l'en-tete : nom du groupe, nom de l'utilisateur, menu
//   3) envoyer une demande d'ouverture ou de fermeture au service des droits

// false : sans connexion, la page Barriere publie encore directement sur MQTT
// true  : il faut etre connecte pour utiliser Ouvrir et Fermer
// A passer a true le jour ou l'ESP32 exige la signature.
const CONNEXION_OBLIGATOIRE = false;

// Texte affiche a l'utilisateur pour chaque motif renvoye par le service
const TEXTES_MOTIFS = {
  DROIT_VALIDE: "droit valide",
  DROIT_EXPIRE: "votre droit d'accès est expiré",
  DROIT_REVOQUE: "votre droit d'accès a été révoqué",
  DROIT_PAS_ENCORE_VALIDE: "votre droit d'accès n'a pas encore commencé",
  AUCUN_DROIT: "vous n'avez aucun droit sur cette barrière",
  UTILISATEUR_DESACTIVE: "votre compte est désactivé",
  UTILISATEUR_INCONNU: "compte inconnu"
};

const CLE_SESSION = "parksystem_session";

// ----- 1) La session -----
// Elle est gardee dans sessionStorage : elle disparait a la fermeture de l'onglet.
// On n'y met que le jeton donne par le serveur, jamais le mot de passe.
let session = null;      // { jeton, nom, role, userId }
try {
  session = JSON.parse(sessionStorage.getItem(CLE_SESSION));
} catch (e) {
  session = null;
}

function estConnecte() {
  return session !== null;
}

function estAdmin() {
  return session !== null && session.role === "admin";
}

function enregistrerSession(nouvelle) {
  session = nouvelle;
  sessionStorage.setItem(CLE_SESSION, JSON.stringify(nouvelle));
}

function oublierSession() {
  session = null;
  sessionStorage.removeItem(CLE_SESSION);
}

// ----- 2) L'en-tete -----
function afficherEntete() {
  // Nom du groupe a cote du titre
  document.getElementById("nom-groupe").textContent = chargerConfig().groupe;

  const nom = document.getElementById("nom-utilisateur");
  const lienConnexion = document.getElementById("lien-connexion");
  const boutonDeconnexion = document.getElementById("bouton-deconnexion");

  if (estConnecte()) {
    nom.textContent = session.nom;
    lienConnexion.hidden = true;
    boutonDeconnexion.hidden = false;
  } else {
    nom.textContent = "";
    lienConnexion.hidden = false;
    boutonDeconnexion.hidden = true;
  }

  // Le journal des droits n'apparait dans le menu que pour l'administrateur
  document.getElementById("lien-journal").hidden = !estAdmin();
}

document.getElementById("bouton-deconnexion").addEventListener("click", () => {
  oublierSession();
  // On recharge la page : elle se reaffiche dans l'etat "non connecte"
  location.reload();
});

// ----- 3) Demande au service des droits -----
// Le navigateur ne publie pas la commande lui-meme : il envoie une DEMANDE au service,
// qui verifie le droit puis publie la commande signee.
// Renvoie un objet { ok, requestId, texte } utilise par barriere.js pour l'affichage.
async function envoyerDemande(action) {
  let reponse;
  try {
    reponse = await fetch("/api/demande", {
      method: "POST",
      headers: { "Content-Type": "application/json", "Authorization": "Bearer " + session.jeton },
      body: JSON.stringify({ action: action })
    });
  } catch (e) {
    return { ok: false, texte: "Service des droits injoignable" };
  }

  if (reponse.status === 401) {
    // Le jeton n'est plus valable (30 minutes) : il faut se reconnecter
    oublierSession();
    afficherEntete();
    return { ok: false, texte: "Session expirée, reconnectez-vous" };
  }

  let donnees = {};
  try {
    donnees = await reponse.json();
  } catch (e) {
    return { ok: false, texte: "Réponse illisible du service des droits" };
  }

  if (donnees.erreur === "BROKER_INJOIGNABLE") {
    return { ok: false, texte: "Droit valide, mais le service n'arrive pas à joindre le broker" };
  }
  if (donnees.autorisee === true) {
    return { ok: true, requestId: donnees.request_id };
  }
  const motif = TEXTES_MOTIFS[donnees.motif] || donnees.motif || donnees.erreur || "raison inconnue";
  return { ok: false, texte: "Demande refusée : " + motif };
}

afficherEntete();
