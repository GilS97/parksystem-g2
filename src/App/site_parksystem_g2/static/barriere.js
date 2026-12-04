// barriere.js - ParkSystem : page Barriere
// Etat de la barriere, schema de la voie, commandes Ouvrir / Fermer, accuse de reception.
// Liaison : MQTT sur WebSocket (bibliotheque MQTT.js, fichier mqtt.min.js)
// Utilise config.js (reglages du broker) et session.js (utilisateur, service des droits)

// Les reglages viennent de la page Parametres (voir config.js)
const CONFIG = chargerConfig();
const BASE = "PARK/" + CONFIG.groupe;
const DELAI_ACK_MS = 5000;     // au-dela, on considere que la barriere ne repond pas

const elConnexion = document.getElementById("connexion");
const elEtat      = document.getElementById("etat");
const elEtatHeure = document.getElementById("etat-heure");
const elAck       = document.getElementById("ack");
const btnOuvrir   = document.getElementById("ouvrir");
const btnFermer   = document.getElementById("fermer");

// Rappel du broker utilise, a cote de la pastille de connexion
document.getElementById("info-broker").textContent = urlBroker(CONFIG);

// Quand la connexion est obligatoire, on le dit des l'ouverture de la page
if (CONNEXION_OBLIGATOIRE && !estConnecte()) {
  afficherAckInitial();
}

// Elements du schema de la voie
const elSchema        = document.getElementById("schema");
const elBras          = document.getElementById("bras");
const elVoiture       = document.getElementById("voiture");
const elCapteurEntree = document.getElementById("capteur-entree");
const elCapteurSortie = document.getElementById("capteur-sortie");
const elTexteEntree   = document.getElementById("texte-entree");
const elTexteSortie   = document.getElementById("texte-sortie");
const elSituation     = document.getElementById("situation");
const elPassage       = document.getElementById("passage");

// Ce qu'on sait de la voie. null = pas encore recu
let etatBarriere = "INCONNU";
let voitureEntree = null;
let voitureSortie = null;

let requestIdEnAttente = "";   // request_id de la commande dont on attend l'ACK
let demandeEnCours = false;    // vrai pendant qu'on attend la reponse du service des droits
let acksRecents = {};          // derniers ACK recus, ranges par request_id
let minuterieAck = null;
let compteur = 0;              // sert a fabriquer des request_id differents

function afficherAckInitial() {
  elAck.textContent = "Connectez-vous pour commander la barrière";
  elAck.className = "ack";
}

function heure() {
  return new Date().toLocaleTimeString("fr-FR");
}

// Affiche le texte de l'accuse de reception. classe = "ok", "refus", "attente" ou ""
function afficherAck(texte, classe) {
  elAck.textContent = texte;
  elAck.className = "ack " + classe;
}

// Les boutons ne servent que si on est connecte et qu'on n'attend pas deja un ACK
function majBoutons() {
  let utilisable = client.connected && requestIdEnAttente === "" && !demandeEnCours;
  // Quand la connexion est obligatoire, il faut aussi etre identifie (voir session.js)
  if (CONNEXION_OBLIGATOIRE && !estConnecte()) {
    utilisable = false;
  }
  btnOuvrir.disabled = !utilisable;
  btnFermer.disabled = !utilisable;
}

// ----- Connexion au broker -----

const options = optionsMqtt(CONFIG, "web");
options.reconnectPeriod = 2000;   // nouvel essai toutes les 2 secondes apres une coupure
const client = mqtt.connect(urlBroker(CONFIG), options);

client.on("connect", () => {
  elConnexion.textContent = "Connecté";
  elConnexion.className = "pastille en-ligne";
  client.subscribe(BASE + "/STATE");
  client.subscribe(BASE + "/ACK");
  client.subscribe(BASE + "/SENSORS");
  majBoutons();
});

client.on("reconnect", () => {
  elConnexion.textContent = "Reconnexion…";
  elConnexion.className = "pastille attente";
});

client.on("close", () => {
  elConnexion.textContent = "Déconnecté";
  elConnexion.className = "pastille hors-ligne";

  // Sans connexion, l'etat affiche et le schema ne sont plus garantis
  elEtat.classList.add("non-confirme");
  elSchema.classList.add("non-confirme");

  if (requestIdEnAttente !== "") {
    clearTimeout(minuterieAck);
    requestIdEnAttente = "";
    afficherAck("Connexion perdue avant l'accusé de réception", "refus");
  }
  majBoutons();
});

// ----- Reception : ACK et STATE -----

client.on("message", (topic, data) => {
  // Les messages sont en JSON ; on ignore ce qui ne l'est pas
  let msg;
  try {
    msg = JSON.parse(data.toString());
  } catch (e) {
    return;
  }

  if (topic === BASE + "/ACK") {
    recevoirAck(msg);
  } else if (topic === BASE + "/STATE") {
    recevoirEtat(msg);
  } else if (topic === BASE + "/SENSORS") {
    recevoirCapteurs(msg);
  }
});

// ACK : {"request_id":"...","status":"OK" ou "REFUS","reason":"..."}
function recevoirAck(msg) {
  // On garde les ACK recents : celui de notre demande peut arriver par MQTT
  // avant meme que le service des droits nous ait donne son request_id.
  if (typeof msg.request_id === "string") {
    acksRecents[msg.request_id] = msg;
  }

  // On ne s'occupe que de l'ACK de notre propre commande
  if (requestIdEnAttente === "" || msg.request_id !== requestIdEnAttente) {
    return;
  }

  clearTimeout(minuterieAck);
  requestIdEnAttente = "";

  if (msg.status === "OK") {
    afficherAck("Commande reçue par la barrière à " + heure(), "ok");
  } else {
    afficherAck("Commande refusée : " + msg.reason, "refus");
  }
  majBoutons();
}

// STATE : {"state":"OUVERTE" ou "FERMEE","request_id":"..."}
function recevoirEtat(msg) {
  const etat = String(msg.state || "INCONNU");

  let classe = "inconnu";
  if (etat === "OUVERTE") {
    classe = "ouverte";
  } else if (etat === "FERMEE") {
    classe = "fermee";
  }

  // textContent : un message recu ne peut pas injecter de HTML dans la page
  elEtat.textContent = etat;
  elEtat.className = "etat " + classe;
  elEtatHeure.textContent = "Dernier état reçu à " + heure();

  // Le schema suit l'etat de la barriere
  etatBarriere = etat;
  if (etat === "OUVERTE") {
    elPassage.textContent = "";   // nouvelle ouverture : on efface l'ancien resultat
  }
  // Champ "passage" envoye par l'ESP32 quand la barriere se referme
  if (etat === "FERMEE" && msg.passage === true) {
    elPassage.textContent = "Dernier passage constaté à " + heure();
  } else if (etat === "FERMEE" && msg.passage === false) {
    elPassage.textContent = "Refermée sans passage à " + heure();
  }
  majSchema();
}

// SENSORS : {"ir_entree":true,"ir_sortie":false}   true = faisceau coupe = voiture presente
function recevoirCapteurs(msg) {
  // On n'accepte que true ou false ; toute autre valeur reste "inconnu" (null)
  voitureEntree = (typeof msg.ir_entree === "boolean") ? msg.ir_entree : null;
  voitureSortie = (typeof msg.ir_sortie === "boolean") ? msg.ir_sortie : null;
  majSchema();
}

// ----- Schema de la voie -----

// Met a jour le dessin d'un capteur : faisceau vert (libre), rouge (coupe) ou gris (inconnu)
function dessinerCapteur(elCapteur, elTexte, presence) {
  if (presence === true) {
    elCapteur.setAttribute("class", "capteur coupe");
    elTexte.textContent = "coupé";
  } else if (presence === false) {
    elCapteur.setAttribute("class", "capteur libre");
    elTexte.textContent = "libre";
  } else {
    elCapteur.setAttribute("class", "capteur inconnu");
    elTexte.textContent = "inconnu";
  }
}

// Redessine tout le schema a partir des trois informations connues :
// etat de la barriere, capteur d'entree, capteur de sortie
function majSchema() {
  elSchema.classList.remove("non-confirme");

  // 1) La barriere
  if (etatBarriere === "OUVERTE") {
    elBras.setAttribute("class", "bras ouverte");
  } else if (etatBarriere === "FERMEE") {
    elBras.setAttribute("class", "bras");
  } else {
    elBras.setAttribute("class", "bras inconnue");
  }

  // 2) Les deux capteurs
  dessinerCapteur(elCapteurEntree, elTexteEntree, voitureEntree);
  dessinerCapteur(elCapteurSortie, elTexteSortie, voitureSortie);

  // 3) La voiture et la phrase qui decrit la situation
  if (voitureEntree === null || voitureSortie === null) {
    elVoiture.setAttribute("class", "voiture cachee");
    elSituation.textContent = "En attente des capteurs…";
    return;
  }

  const ouverte = (etatBarriere === "OUVERTE");
  let positionVoiture = 0;     // abscisse de la voiture sur le dessin, 0 = pas de voiture
  let texte = "";

  if (voitureEntree && voitureSortie) {
    positionVoiture = 260;     // sous la barriere, entre les deux capteurs
    texte = "Passage en cours";
  } else if (voitureEntree) {
    positionVoiture = 120;     // devant le capteur d'entree
    texte = ouverte ? "Voiture à l'entrée, passage autorisé" : "Voiture en attente à l'entrée";
  } else if (voitureSortie) {
    positionVoiture = 400;     // devant le capteur de sortie
    texte = "Voiture à la sortie";
  } else {
    texte = ouverte ? "Barrière ouverte, voie libre" : "Aucune voiture";
  }

  if (positionVoiture === 0) {
    elVoiture.setAttribute("class", "voiture cachee");
  } else {
    elVoiture.setAttribute("class", "voiture");
    elVoiture.style.transform = "translateX(" + positionVoiture + "px)";
  }
  elSituation.textContent = texte;
}

// ----- Envoi d'une commande -----

// Arme le delai d'attente de l'ACK de la barriere
function attendreAck(requestId) {
  requestIdEnAttente = requestId;
  majBoutons();   // evite le double clic pendant l'attente

  // L'ACK est peut-etre deja arrive pendant qu'on attendait le service
  if (acksRecents[requestId]) {
    recevoirAck(acksRecents[requestId]);
    return;
  }

  // Si l'ESP32 ne repond pas, on le dit et on libere les boutons
  minuterieAck = setTimeout(() => {
    requestIdEnAttente = "";
    afficherAck("Pas de réponse de la barrière", "refus");
    majBoutons();
  }, DELAI_ACK_MS);
}

// Utilisateur connecte : on passe par le service des droits, qui decide et signe
async function commandeParService(action) {
  demandeEnCours = true;
  majBoutons();
  afficherAck("Demande " + action + " envoyée au service des droits…", "attente");

  const resultat = await envoyerDemande(action);   // fonction de session.js
  demandeEnCours = false;

  if (!resultat.ok) {
    afficherAck(resultat.texte, "refus");
    majBoutons();
    return;
  }
  afficherAck("Droit valide, commande envoyée, en attente de la barrière…", "attente");
  attendreAck(resultat.requestId);
}

// Sans connexion : ancien fonctionnement, la page publie elle-meme sur MQTT.
// L'ESP32 refusera ces commandes des qu'il exigera la signature.
function commandeDirecte(action) {
  // Identifiant unique : l'heure en millisecondes + un compteur
  compteur = compteur + 1;
  const requestId = "req-" + Date.now() + "-" + compteur;

  const message = {
    request_id: requestId,
    action: action,
    user_id: CONFIG.userId,
    issued_at: new Date().toISOString().slice(0, 19) + "Z"   // ex : 2026-11-27T12:49:07Z
  };

  afficherAck("Commande " + action + " envoyée, en attente de la barrière…", "attente");

  // retain false : une commande ne doit jamais etre rejouee plus tard
  client.publish(BASE + "/CMD", JSON.stringify(message), { qos: 1, retain: false });
  attendreAck(requestId);
}

// action vaut "OUVRIR" ou "FERMER"
function commande(action) {
  if (!client.connected || requestIdEnAttente !== "" || demandeEnCours) {
    return;
  }
  if (estConnecte()) {
    commandeParService(action);
  } else if (CONNEXION_OBLIGATOIRE) {
    afficherAck("Connectez-vous pour commander la barrière", "refus");
  } else {
    commandeDirecte(action);
  }
}

btnOuvrir.addEventListener("click", () => commande("OUVRIR"));
btnFermer.addEventListener("click", () => commande("FERMER"));
