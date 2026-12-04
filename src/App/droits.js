// droits.js - ParkSystem : connexion de l'utilisateur et journal des demandes
// A charger AVANT app.js. Parle au serveur Flask de la Raspberry Pi (routes /api/...).
//
// Principe : le navigateur ne publie plus la commande lui-meme. Il envoie une DEMANDE
// au service des droits, qui verifie le droit puis publie la commande signee.

// false : sans connexion, la page publie encore directement sur MQTT (comme avant)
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

const formConnexion   = document.getElementById("form-connexion");
const blocConnecte    = document.getElementById("bloc-connecte");
const infoUtilisateur = document.getElementById("info-utilisateur");
const messageConnexion = document.getElementById("message-connexion");
const sectionJournal  = document.getElementById("journal-droits");
const corpsJournal    = document.getElementById("corps-journal");
const infoJournal     = document.getElementById("info-journal");

// La session est gardee dans sessionStorage : elle disparait a la fermeture de l'onglet.
// On n'y met que le jeton donne par le serveur, jamais le mot de passe.
let session = null;      // { jeton, nom, role, userId }
try {
  session = JSON.parse(sessionStorage.getItem("parksystem_session"));
} catch (e) {
  session = null;
}

function estConnecte() {
  return session !== null;
}

function messageUtilisateur(texte, type) {
  messageConnexion.textContent = texte;
  messageConnexion.className = "message " + type;
}

// Met la page dans l'etat "connecte" ou "deconnecte"
function afficherSession() {
  if (estConnecte()) {
    formConnexion.hidden = true;
    blocConnecte.hidden = false;
    infoUtilisateur.textContent = "Connecté : " + session.nom + " (" + session.userId + ", " + session.role + ")";
    sectionJournal.hidden = (session.role !== "admin");   // le journal est reserve a l'administrateur
  } else {
    formConnexion.hidden = false;
    blocConnecte.hidden = true;
    sectionJournal.hidden = true;
    corpsJournal.replaceChildren();
  }
  // majBoutons est dans app.js, charge apres ce fichier : on verifie qu'elle existe deja
  if (typeof majBoutons === "function") {
    majBoutons();
  }
}

function deconnecter(raison) {
  session = null;
  sessionStorage.removeItem("parksystem_session");
  afficherSession();
  messageUtilisateur(raison || "Vous êtes déconnecté.", "info");
}

// ----- Connexion -----
formConnexion.addEventListener("submit", async (evenement) => {
  evenement.preventDefault();   // pas de rechargement de la page

  const userId = document.getElementById("champ-user").value.trim();
  const motDePasse = document.getElementById("champ-mdp").value;
  if (userId === "" || motDePasse === "") {
    messageUtilisateur("Saisir l'identifiant et le mot de passe.", "erreur");
    return;
  }

  messageUtilisateur("Connexion…", "info");
  try {
    const reponse = await fetch("/api/connexion", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ user_id: userId, mot_de_passe: motDePasse })
    });

    if (reponse.status === 401) {
      messageUtilisateur("Identifiant ou mot de passe incorrect.", "erreur");
      return;
    }
    if (!reponse.ok) {
      throw new Error("Erreur HTTP " + reponse.status);
    }

    const donnees = await reponse.json();
    session = { jeton: donnees.jeton, nom: donnees.nom, role: donnees.role, userId: userId };
    sessionStorage.setItem("parksystem_session", JSON.stringify(session));

    document.getElementById("champ-mdp").value = "";   // on ne laisse pas le mot de passe dans le champ
    afficherSession();
    messageUtilisateur("", "info");
  } catch (e) {
    messageUtilisateur("Service des droits injoignable : " + e.message, "erreur");
  }
});

document.getElementById("deconnexion").addEventListener("click", () => deconnecter());

// ----- Envoi d'une demande au service des droits -----
// Renvoie un objet { ok, requestId, texte } que app.js utilise pour l'affichage.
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
    deconnecter("Session expirée, reconnectez-vous.");
    return { ok: false, texte: "Session expirée" };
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

// ----- Journal des demandes (administrateur) -----
document.getElementById("charger-journal").addEventListener("click", async () => {
  corpsJournal.replaceChildren();
  infoJournal.textContent = "Chargement…";
  try {
    const reponse = await fetch("/api/journal", { headers: { "Authorization": "Bearer " + session.jeton } });
    if (reponse.status === 401 || reponse.status === 403) {
      infoJournal.textContent = "Accès refusé : réservé à l'administrateur connecté.";
      return;
    }
    if (!reponse.ok) {
      throw new Error("Erreur HTTP " + reponse.status);
    }
    const lignes = await reponse.json();
    for (const l of lignes) {
      const tr = corpsJournal.insertRow();
      const cases = [
        l.recue_le,
        l.utilisateur_id,
        l.action,
        l.autorisee ? "oui" : "non",
        l.motif,
        l.ack || "—",
        l.etat_final || "—",
        l.passage === true ? "oui" : (l.passage === false ? "non" : "—")
      ];
      for (const valeur of cases) {
        tr.insertCell().textContent = valeur;    // textContent : pas de HTML injecte
      }
    }
    infoJournal.textContent = lignes.length + " demande(s), heures en UTC";
  } catch (e) {
    infoJournal.textContent = e.message;
  }
});

afficherSession();
